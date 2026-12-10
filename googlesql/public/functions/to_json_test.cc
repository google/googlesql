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

// Tests for TO_JSON functions.
#include "googlesql/public/functions/to_json.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "google/protobuf/wrappers.pb.h"
#include "googlesql/common/float_margin.h"
#include "googlesql/common/internal_value.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/compliance/functions_testlib.h"
#include "googlesql/public/functions/date_time_util.h"
#include "googlesql/public/functions/unsupported_fields.pb.h"
#include "googlesql/public/json_value.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/numeric_value.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/pico_time.h"
#include "googlesql/public/timestamp_picos_value.h"
#include "googlesql/public/types/proto_type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/types/value_equality_check_options.h"
#include "googlesql/public/value.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "googlesql/testing/test_function.h"
#include "googlesql/testing/test_value.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/cleanup/cleanup.h"
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/substitute.h"
#include "absl/time/time.h"
#include "googlesql/base/map_util.h"

ABSL_DECLARE_FLAG(size_t, googlesql_enough_stack_bytes);

namespace googlesql {
namespace functions {
namespace {

using ::testing::HasSubstr;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr UnsupportedFieldsEnum::UnsupportedFields kUnsupportFieldsDefault =
    UnsupportedFieldsEnum::FAIL;
constexpr absl::StatusCode kUnimplemented = absl::StatusCode::kUnimplemented;

MATCHER_P(EqualsJson, json_string, "") {
  absl::StatusOr<JSONValue> expected = JSONValue::ParseJSONString(json_string);
  if (!expected.ok()) {
    *result_listener << "Failed to parse expected JSON string: " << json_string
                     << " with status: " << expected.status();
    return false;
  }
  if (arg.GetConstRef() == expected.value().GetConstRef()) {
    return true;
  }
  *result_listener << "Expected json "
                   << expected.value().GetConstRef().ToString() << ", but got "
                   << arg.GetConstRef().ToString();
  return false;
}

TEST(ToJsonTest, Compliance) {
  const std::vector<FunctionTestCall> tests = GetFunctionTestsToJson();
  const QueryParamsWithResult::FeatureSet default_feature_set = {
      FEATURE_CIVIL_TIME, FEATURE_TIMESTAMP_NANOS};

  for (const FunctionTestCall& test : tests) {
    if (std::any_of(test.params.params().begin(), test.params.params().end(),
                    [](const Value& param) { return param.is_null(); })) {
      continue;
    }
    const Value& input_value = test.params.param(0);
    const bool stringify_wide_numbers = test.params.params().size() == 2
                                            ? test.params.param(1).bool_value()
                                            : false;
    SCOPED_TRACE(absl::Substitute("$0('$1', '$2')", test.function_name,
                                  input_value.ShortDebugString(),
                                  stringify_wide_numbers));
    const QueryParamsWithResult::ResultMap results = test.params.results();
    googlesql::LanguageOptions language_options;
    if (results.size() == 1 &&
        googlesql_base::ContainsKey(results.begin()->first,
                         FEATURE_JSON_STRICT_NUMBER_PARSING)) {
      language_options.EnableLanguageFeature(
          FEATURE_JSON_STRICT_NUMBER_PARSING);
    }
    absl::StatusOr<JSONValue> output =
        ToJson(input_value, stringify_wide_numbers, language_options,
               /*canonicalize_zero=*/true);

    // If the test is conditioned on civil time with nanos, use that result.
    // Otherwise just use the default result.
    const QueryParamsWithResult::Result* result =
        googlesql_base::FindOrNull(results, default_feature_set);
    const Value expected_result_value =
        result == nullptr ? results.begin()->second.result : result->result;
    const absl::Status expected_status =
        result == nullptr ? results.begin()->second.status : result->status;
    FloatMargin margin = result == nullptr
                             ? results.begin()->second.float_margin
                             : result->float_margin;

    if (expected_status.ok()) {
      if (margin.IsExactEquality()) {
        EXPECT_EQ(expected_result_value,
                  values::Json(std::move(output.value())));
      } else {
        // For float and double, allow margin comparison.
        InternalValue::Equals(
            expected_result_value, values::Json(std::move(output.value())),
            ValueEqualityCheckOptions{.float_margin = margin});
      }
    } else {
      EXPECT_EQ(output.status().code(), expected_status.code());
    }
  }
}

TEST(ToJsonTest, LegacyCanonicalizeZeroDouble) {
  googlesql::LanguageOptions language_options;

  absl::StatusOr<JSONValue> output = ToJson(
      Value::Double(-0.0), /*stringify_wide_numbers=*/false, language_options,
      /*canonicalize_zero=*/false, kUnsupportFieldsDefault);
  GOOGLESQL_ASSERT_OK(output);
  EXPECT_EQ(values::Json(std::move(output.value())),
            values::Json(JSONValue(-0.0)));
}

TEST(ToJsonTest, LegacyCanonicalizeZeroFloat) {
  googlesql::LanguageOptions language_options;
  absl::StatusOr<JSONValue> output = ToJson(
      Value::Float(-0.0f), /*stringify_wide_numbers=*/false, language_options,
      /*canonicalize_zero=*/false, kUnsupportFieldsDefault);
  GOOGLESQL_ASSERT_OK(output);
  EXPECT_EQ(values::Json(std::move(output.value())),
            values::Json(JSONValue(-0.0)));
}

TEST(ToJsonTest, GraphNode) {
  googlesql::LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  const Value p0_value = Value::String("v0");
  const Value p1_value = Value::Int32(1);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value node,
      test_values::GraphNode({"graph_name"}, "id",
                             {{"P0", p0_value}, {"p1", p1_value}},
                             {"label_2", "label_1"}, "ElementTable"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(node, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(JSONValue expectation,
                       JSONValue::ParseJSONString(absl::Substitute(
                           R"json({
    "element_definition_name":"ElementTable",
    "identifier": "$0",
    "kind": "node",
    "labels": ["label_1", "label_2"],
    "properties": {
      "P0": "v0",
      "p1": 1
    }
  })json",
                           absl::Base64Escape("id"))));
  EXPECT_EQ(values::Json(std::move(output)),
            values::Json(std::move(expectation)));
}

TEST(ToJsonTest, GraphEdge) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  const Value p0_value = Value::String("v0");
  const Value p1_value = Value::Int32(1);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value edge,
      test_values::GraphEdge({"graph_name"}, "id",
                             {{"P0", p0_value}, {"p1", p1_value}},
                             {"label_2", "label_1"}, "ElementTable",
                             "src_node_id", "dst_node_id"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(edge, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue expectation,
      JSONValue::ParseJSONString(absl::Substitute(
          R"json({
    "element_definition_name":"ElementTable",
    "identifier": "$0",
    "kind": "edge",
    "labels": ["label_1", "label_2"],
    "properties": {
      "P0": "v0",
      "p1": 1
    },
    "source_node_identifier": "$1",
    "destination_node_identifier": "$2"
  })json",
          absl::Base64Escape("id"), absl::Base64Escape("src_node_id"),
          absl::Base64Escape("dst_node_id"))));
  EXPECT_EQ(values::Json(std::move(output)),
            values::Json(std::move(expectation)));
}

TEST(ToJsonTest, DynamicGraphNode) {
  googlesql::LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  const Value p0_value = Value::String("v0");
  const Value p1_value = Value::Int32(1);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(JSONValue dynamic_properties,
                       JSONValue::ParseJSONString(R"json({
    "P1": "random string value",
    "p3": 3
  })json"));
  const Value node = test_values::DynamicGraphNode(
      {"graph_name"}, "id", {{"P0", p0_value}, {"p1", p1_value}},
      dynamic_properties.GetConstRef(), /*static_labels=*/{"label_1"},
      /*dynamic_labels=*/{"label_1", "lABeL_1", "lABeL_2"}, "ElementTable");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(node, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(JSONValue expectation,
                       JSONValue::ParseJSONString(absl::Substitute(
                           R"json({
    "element_definition_name":"ElementTable",
    "identifier": "$0",
    "kind": "node",
    "labels": ["label_1", "lABeL_2"],
    "properties": {
      "P0": "v0",
      "p1": 1,
      "p3": 3
    }
  })json",
                           absl::Base64Escape("id"))));
  EXPECT_EQ(values::Json(std::move(output)),
            values::Json(std::move(expectation)));
}

TEST(ToJsonTest, DynamicGraphEdge) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  const Value p0_value = Value::String("v0");
  const Value p1_value = Value::Int32(1);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(JSONValue dynamic_properties,
                       JSONValue::ParseJSONString(R"json({
    "P1": "random string value",
    "p3": 3
  })json"));
  const Value edge = test_values::DynamicGraphEdge(
      {"graph_name"}, "id", {{"P0", p0_value}, {"p1", p1_value}},
      dynamic_properties.GetConstRef(),
      /*static_labels=*/{"label_1"},
      /*dynamic_labels=*/{"label_1", "lABeL_1", "lABeL_2"}, "ElementTable",
      "src_node_id", "dst_node_id");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(edge, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue expectation,
      JSONValue::ParseJSONString(absl::Substitute(
          R"json({
    "element_definition_name":"ElementTable",
    "identifier": "$0",
    "kind": "edge",
    "labels": ["label_1", "lABeL_2"],
    "properties": {
      "P0": "v0",
      "p1": 1,
      "p3": 3
    },
    "source_node_identifier": "$1",
    "destination_node_identifier": "$2"
  })json",
          absl::Base64Escape("id"), absl::Base64Escape("src_node_id"),
          absl::Base64Escape("dst_node_id"))));
  EXPECT_EQ(values::Json(std::move(output)),
            values::Json(std::move(expectation)));
}

TEST(ToJsonTest, GraphPath) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  const Value p0_value = Value::String("v0");
  const Value p1_value = Value::Int32(1);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value node1,
      test_values::GraphNode({"graph_name"}, "src_node_id",
                             {{"P0", p0_value}, {"p1", p1_value}},
                             {"label_2", "label_1"}, "ElementTable"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value edge,
      test_values::GraphEdge({"graph_name"}, "id",
                             {{"P0", p0_value}, {"p1", p1_value}},
                             {"label_2", "label_1"}, "ElementTable",
                             "src_node_id", "dst_node_id"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value node2,
      test_values::GraphNode({"graph_name"}, "dst_node_id",
                             {{"P0", p0_value}, {"p1", p1_value}},
                             {"label_2", "label_1"}, "ElementTable"));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value path,
                       Value::MakeGraphPath(test_values::MakeGraphPathType(
                                                node1.type()->AsGraphElement(),
                                                edge.type()->AsGraphElement()),
                                            {node1, edge, node2}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(path, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue expectation,
      JSONValue::ParseJSONString(absl::Substitute(
          R"json([
    {
      "element_definition_name":"ElementTable",
      "identifier": "$0",
      "kind": "node",
      "labels": ["label_1", "label_2"],
      "properties": {
        "P0": "v0",
        "p1": 1
      }
    },
    {
      "element_definition_name":"ElementTable",
      "identifier": "$1",
      "kind": "edge",
      "labels": ["label_1", "label_2"],
      "properties": {
        "P0": "v0",
        "p1": 1
      },
      "source_node_identifier": "$2",
      "destination_node_identifier": "$3"
    },
    {
      "element_definition_name":"ElementTable",
      "identifier": "$4",
      "kind": "node",
      "labels": ["label_1", "label_2"],
      "properties": {
        "P0": "v0",
        "p1": 1
      }
    }
  ])json",
          absl::Base64Escape("src_node_id"), absl::Base64Escape("id"),
          absl::Base64Escape("src_node_id"), absl::Base64Escape("dst_node_id"),
          absl::Base64Escape("dst_node_id"))));

  EXPECT_EQ(values::Json(std::move(output)),
            values::Json(std::move(expectation)));
}

TEST(ToJsonTest, FloatDoubleSpecials) {
  googlesql::LanguageOptions language_options;
  double nan_d = std::numeric_limits<double>::quiet_NaN();
  double inf_d = std::numeric_limits<double>::infinity();
  double ninf_d = -std::numeric_limits<double>::infinity();
  float nan_f = std::numeric_limits<float>::quiet_NaN();
  float inf_f = std::numeric_limits<float>::infinity();
  float ninf_f = -std::numeric_limits<float>::infinity();

  // Doubles
  EXPECT_THAT(ToJson(Value::Double(nan_d), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("NaN")")));
  EXPECT_THAT(ToJson(Value::Double(inf_d), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("Infinity")")));
  EXPECT_THAT(ToJson(Value::Double(ninf_d), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("-Infinity")")));

  // Floats
  EXPECT_THAT(ToJson(Value::Float(nan_f), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("NaN")")));
  EXPECT_THAT(ToJson(Value::Float(inf_f), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("Infinity")")));
  EXPECT_THAT(ToJson(Value::Float(ninf_f), false, language_options, true),
              IsOkAndHolds(EqualsJson(R"("-Infinity")")));

  // Nulls
  EXPECT_THAT(ToJson(values::NullDouble(), false, language_options, true),
              IsOkAndHolds(EqualsJson("null")));
  EXPECT_THAT(ToJson(values::NullFloat(), false, language_options, true),
              IsOkAndHolds(EqualsJson("null")));

  // Arrays
  EXPECT_THAT(ToJson(values::DoubleArray({nan_d, inf_d, ninf_d}), false,
                     language_options, true),
              IsOkAndHolds(EqualsJson(R"(["NaN","Infinity","-Infinity"])")));

  EXPECT_THAT(ToJson(values::FloatArray({nan_f, inf_f, ninf_f}), false,
                     language_options, true),
              IsOkAndHolds(EqualsJson(R"(["NaN","Infinity","-Infinity"])")));

  EXPECT_THAT(ToJson(values::DoubleArray({inf_d, inf_d}), false,
                     language_options, true),
              IsOkAndHolds(EqualsJson(R"(["Infinity","Infinity"])")));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_with_nulls1,
      Value::MakeArray(types::DoubleArrayType(),
                       {values::NullDouble(), Value::Double(1.5),
                        Value::Double(inf_d), values::NullDouble()}));
  EXPECT_THAT(ToJson(array_with_nulls1, false, language_options, true),
              IsOkAndHolds(EqualsJson(R"([null,1.5,"Infinity",null])")));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_with_nulls2,
      Value::MakeArray(types::DoubleArrayType(),
                       {values::NullDouble(), values::NullDouble(),
                        Value::Double(1.5), Value::Double(inf_d)}));
  EXPECT_THAT(ToJson(array_with_nulls2, false, language_options, true),
              IsOkAndHolds(EqualsJson(R"([null,null,1.5,"Infinity"])")));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_with_nulls3,
      Value::MakeArray(types::DoubleArrayType(),
                       {Value::Double(1.5), Value::Double(inf_d),
                        values::NullDouble(), values::NullDouble()}));
  EXPECT_THAT(ToJson(array_with_nulls3, false, language_options, true),
              IsOkAndHolds(EqualsJson(R"([1.5,"Infinity",null,null])")));
}

struct PicosTestCase {
  std::string input_string;
  std::string expected_string;
};

using PicosTest = ::testing::TestWithParam<PicosTestCase>;

TEST_P(PicosTest, ToJson) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_TIMESTAMP_PICOS);

  const PicosTestCase& test_case = GetParam();

  PicoTime pico_time;
  GOOGLESQL_ASSERT_OK(functions::ConvertStringToTimestamp(
      test_case.input_string, absl::UTCTimeZone(), /*allow_tz_in_str=*/true,
      &pico_time));
  const Value v = Value::Timestamp(TimestampPicosValue(pico_time));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue result,
      ToJson(v, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false, kUnsupportFieldsDefault));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(JSONValue expectation,
                       JSONValue::ParseJSONString(absl::Substitute(
                           R"json("$0")json", test_case.expected_string)));

  EXPECT_EQ(values::Json(std::move(result)),
            values::Json(std::move(expectation)));
}

INSTANTIATE_TEST_SUITE_P(
    PicosTestSuite, PicosTest,
    ::testing::ValuesIn<PicosTestCase>({
        {"2017-06-25 12:34:56.123456", "2017-06-25T12:34:56.123456Z"},

        {"2017-06-25 05:13:00", "2017-06-25T05:13:00Z"},

        {"2017-06-25 23:34:56.123456789123",
         "2017-06-25T23:34:56.123456789123Z"},

        {"2017-06-25 23:34:56.12345678912",
         "2017-06-25T23:34:56.123456789120Z"},

        {"2017-06-25 23:34:56.1234567891", "2017-06-25T23:34:56.123456789100Z"},

        {"2017-06-25 23:34:56.123456789", "2017-06-25T23:34:56.123456789Z"},

        {"2017-06-25 23:34:56.12345678", "2017-06-25T23:34:56.123456780Z"},

        {"2017-06-25 23:34:56.1234567", "2017-06-25T23:34:56.123456700Z"},

        {"2017-06-25 23:34:56.123456", "2017-06-25T23:34:56.123456Z"},

        {"2017-06-25 12:34:56.12345", "2017-06-25T12:34:56.123450Z"},

        {"2017-06-25 12:34:56.123", "2017-06-25T12:34:56.123Z"},

        {"2017-06-25 12:34:56.12", "2017-06-25T12:34:56.120Z"},

        {"2017-06-25 12:34:56.1", "2017-06-25T12:34:56.100Z"},

        {"2017-06-25 12:34:00", "2017-06-25T12:34:00Z"},

        {"2017-06-25 12:00:00", "2017-06-25T12:00:00Z"},

        {"1918-11-11", "1918-11-11T00:00:00Z"},

        {"0001-01-01", "0001-01-01T00:00:00Z"},

        {"9999-12-31 23:59:59.999999999999",
         "9999-12-31T23:59:59.999999999999Z"},
    }));

struct VariantToJsonTestCase {
  std::string test_name;
  Value variant_value;
  bool stringify_wide_numbers = false;
  std::string expected_json;
};

class ToJsonVariantTest
    : public ::testing::TestWithParam<VariantToJsonTestCase> {};

TEST_P(ToJsonVariantTest, ConvertsVariantToJson) {
  const VariantToJsonTestCase& test_case = GetParam();
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_case.variant_value, test_case.stringify_wide_numbers,
                     language_options, /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(test_case.expected_json)));
}

std::vector<VariantToJsonTestCase> GetVariantToJsonTestCases() {
  Value struct_val =
      test_values::Struct({{"name", Value::String("Alice")},
                           {"joined", Value::Date(20692)}});  // 2026-08-27

  Value dup_struct_val =
      test_values::Struct({{"a", Value::Int64(1)}, {"a", Value::Int64(2)}});

  Value dup_struct_unsupported_second = test_values::Struct(
      {{"a", Value::Int64(1)},
       {"a", test_values::Map({{Value::Int64(1), Value::String("x")}})}});

  Value string_map_val =
      test_values::Map({{Value::String("banana"), Value::Int64(20)},
                        {Value::String("apple"), Value::Int64(10)}});

  Value string_map_with_null_key =
      test_values::Map({{Value::NullString(), Value::Int64(1)},
                        {Value::String("a"), Value::Int64(2)}});

  Value array_with_null =
      Value::Array(types::Int64ArrayType(),
                   {Value::Int64(1), Value::Int64(2), Value::NullInt64()});

  Value heterogeneous_variant_array = Value::Array(
      types::VariantArrayType(), {test_values::Variant(Value::Int64(1)),
                                  test_values::Variant(Value::String("a")),
                                  test_values::Variant(Value::Bool(true))});

  Value sql_struct_with_variant =
      test_values::Struct({{"v", test_values::Variant(Value::Int64(42))}});

  Value sql_array_with_variants = Value::Array(
      types::VariantArrayType(), {test_values::Variant(Value::Int64(1)),
                                  Value::VariantNull(), Value::NullVariant()});

  const ProtoType* nullable_int_type =
      test_values::MakeProtoType(googlesql_test::NullableInt::descriptor());
  googlesql_test::NullableInt proto_set;
  proto_set.set_value(123);
  Value proto_set_val =
      Value::Proto(nullable_int_type, proto_set.SerializeAsCord());
  googlesql_test::NullableInt proto_unset;
  Value proto_unset_val =
      Value::Proto(nullable_int_type, proto_unset.SerializeAsCord());

  Value wide_int_struct = test_values::Struct(
      {{"id", Value::Int64(9007199254740993LL)}, {"name", Value::String("A")}});

  return {
      {
          .test_name = "SqlNullVariantProducesJsonNull",
          .variant_value = Value::NullVariant(),
          .expected_json = "null",
      },
      {
          .test_name = "VariantNullProducesJsonNull",
          .variant_value = Value::VariantNull(),
          .expected_json = "null",
      },
      {
          .test_name = "StructObject",
          .variant_value = test_values::Variant(struct_val),
          .expected_json = R"({"joined":"2026-08-27","name":"Alice"})",
      },
      {
          .test_name = "EmptyStructObject",
          .variant_value =
              test_values::Variant(Value::Struct(types::EmptyStructType(), {})),
          .expected_json = "{}",
      },
      {
          .test_name = "StructDuplicateKeysRetainsFirstOccurrence",
          .variant_value = test_values::Variant(dup_struct_val),
          .expected_json = R"({"a":1})",
      },
      {
          .test_name = "StructDuplicateKeySkipsUnsupportedSecondField",
          .variant_value = test_values::Variant(dup_struct_unsupported_second),
          .expected_json = R"({"a":1})",
      },
      {
          .test_name = "StringKeyedMapObject",
          .variant_value = test_values::Variant(string_map_val),
          .expected_json = R"({"apple":10,"banana":20})",
      },
      {
          .test_name = "StringKeyedMapWithNullKeyOmitsNullEntry",
          .variant_value = test_values::Variant(string_map_with_null_key),
          .expected_json = R"({"a":2})",
      },
      {
          .test_name = "EmptyArray",
          .variant_value =
              test_values::Variant(Value::EmptyArray(types::Int64ArrayType())),
          .expected_json = "[]",
      },
      {
          .test_name = "ArrayWithNullElement",
          .variant_value = test_values::Variant(array_with_null),
          .expected_json = "[1,2,null]",
      },
      {
          .test_name = "HeterogeneousVariantArray",
          .variant_value = test_values::Variant(heterogeneous_variant_array),
          .expected_json = R"([1,"a",true])",
      },
      {
          .test_name = "VariantNestedInSqlStruct",
          .variant_value = sql_struct_with_variant,
          .expected_json = R"({"v":42})",
      },
      {
          .test_name = "VariantNestedInSqlArray",
          .variant_value = sql_array_with_variants,
          .expected_json = "[1,null,null]",
      },
      {
          .test_name = "DoubleNaN",
          .variant_value = test_values::Variant(
              Value::Double(std::numeric_limits<double>::quiet_NaN())),
          .expected_json = R"("NaN")",
      },
      {
          .test_name = "DoubleInfinity",
          .variant_value = test_values::Variant(
              Value::Double(std::numeric_limits<double>::infinity())),
          .expected_json = R"("Infinity")",
      },
      {
          .test_name = "DoubleNegInfinity",
          .variant_value = test_values::Variant(
              Value::Double(-std::numeric_limits<double>::infinity())),
          .expected_json = R"("-Infinity")",
      },
      {
          .test_name = "ProtoObjectWithSetField",
          .variant_value = test_values::Variant(proto_set_val),
          .expected_json = R"({"value":123})",
      },
      {
          .test_name = "ProtoObjectWithUnsetFieldSerializesAsNull",
          .variant_value = test_values::Variant(proto_unset_val),
          .expected_json = R"({"value":null})",
      },
      {
          .test_name = "WideNumbersUnstringifiedByDefault",
          .variant_value = test_values::Variant(wide_int_struct),
          .stringify_wide_numbers = false,
          .expected_json = R"({"id":9007199254740993,"name":"A"})",
      },
      {
          .test_name = "WideNumbersStringifiedWhenRequested",
          .variant_value = test_values::Variant(wide_int_struct),
          .stringify_wide_numbers = true,
          .expected_json = R"({"id":"9007199254740993","name":"A"})",
      },
      {
          .test_name = "RangeCatchAllType",
          .variant_value = test_values::Variant(
              test_values::Range(Value::Date(18628), Value::Date(18637))),
          .expected_json = R"({"start":"2021-01-01","end":"2021-01-10"})",
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantToJsonTests, ToJsonVariantTest,
    ::testing::ValuesIn(GetVariantToJsonTestCases()),
    [](const ::testing::TestParamInfo<VariantToJsonTestCase>& info) {
      return info.param.test_name;
    });

TEST(ToJsonVariantErrorTest, NonStringKeyedMapReturnsOutOfRangeError) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(int_map_val),
                     /*stringify_wide_numbers=*/false, language_options),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     NonStringKeyedMapIgnoreReturnsJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(int_map_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              IsOkAndHolds(EqualsJson("null")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     NonStringKeyedMapPlaceholderReturnsPlaceholderString) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(int_map_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson(R"("Unsupported: MAP<INT64, STRING>")")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     StructWithUnsupportedFieldIgnoreSetsFieldToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value struct_val =
      test_values::Struct({{"a", Value::Int64(1)}, {"m", int_map_val}});
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(struct_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              IsOkAndHolds(EqualsJson(R"({"a":1,"m":null})")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     StructWithUnsupportedFieldPlaceholderSetsFieldPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value struct_val =
      test_values::Struct({{"a", Value::Int64(1)}, {"m", int_map_val}});
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(struct_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(
          EqualsJson(R"({"a":1,"m":"Unsupported: MAP<INT64, STRING>"})")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ArrayOfUnsupportedElementFailReturnsOutOfRange) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(int_map_val.type()),
                       {int_map_val}));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(array_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ArrayOfUnsupportedElementIgnoreSetsElementToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(int_map_val.type()),
                       {int_map_val}));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(array_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              IsOkAndHolds(EqualsJson("[null]")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ArrayOfUnsupportedElementPlaceholderSetsElementPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(int_map_val.type()),
                       {int_map_val}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(array_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson(R"(["Unsupported: MAP<INT64, STRING>"])")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     HeterogeneousVariantArrayFailReturnsOutOfRange) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(array_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfVariantUnsupportedElementIgnoreSetsElementToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
      IsOkAndHolds(EqualsJson("[1, null]")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfVariantUnsupportedElementPlaceholderSetsElementPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson(R"([1, "Unsupported: MAP<INT64, STRING>"])")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlStructWithVariantUnsupportedFieldIgnoreSetsFieldToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value struct_val = test_values::Struct(
      {{"a", Value::Int64(1)}, {"m", test_values::Variant(int_map_val)}});
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(struct_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
      IsOkAndHolds(EqualsJson(R"({"a":1,"m":null})")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlStructWithVariantUnsupportedFieldPlaceholderSetsFieldPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value struct_val = test_values::Struct(
      {{"a", Value::Int64(1)}, {"m", test_values::Variant(int_map_val)}});
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(struct_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(
          EqualsJson(R"({"a":1,"m":"Unsupported: MAP<INT64, STRING>"})")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfStructWithVariantUnsupportedFieldFailReturnsOutOfRange) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value s1 = test_values::Struct(
      {{"a", Value::Int64(1)}, {"m", test_values::Variant(Value::Int64(2))}});
  Value s2 = test_values::Struct(
      {{"a", Value::Int64(3)}, {"m", test_values::Variant(int_map_val)}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(s1.type()), {s1, s2}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfStructWithVariantUnsupportedFieldIgnoreSetsFieldToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value s1 = test_values::Struct(
      {{"a", Value::Int64(1)}, {"m", test_values::Variant(Value::Int64(2))}});
  Value s2 = test_values::Struct(
      {{"a", Value::Int64(3)}, {"m", test_values::Variant(int_map_val)}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(s1.type()), {s1, s2}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
      IsOkAndHolds(EqualsJson(R"([{"a":1,"m":2},{"a":3,"m":null}])")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfStructWithVariantUnsupportedFieldPlaceholderSetsField) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value s1 = test_values::Struct(
      {{"a", Value::Int64(1)}, {"m", test_values::Variant(Value::Int64(2))}});
  Value s2 = test_values::Struct(
      {{"a", Value::Int64(3)}, {"m", test_values::Variant(int_map_val)}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(s1.type()), {s1, s2}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson(
          R"([{"a":1,"m":2},{"a":3,"m":"Unsupported: MAP<INT64, STRING>"}])")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     SqlArrayOfStructWithVariantArrayIgnoreAndPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value inner_arr,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  Value s = test_values::Struct({{"arr", inner_arr}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_val,
      Value::MakeArray(test_values::MakeArrayType(s.type()), {s}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
      IsOkAndHolds(EqualsJson(R"([{"arr":[1,null]}])")));
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(
          EqualsJson(R"([{"arr":[1,"Unsupported: MAP<INT64, STRING>"]}])")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     VariantEmptyArrayOfUnsupportedTypeReturnsEmptyJsonArray) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value empty_array =
      Value::EmptyArray(test_values::MakeArrayType(int_map_val.type()));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(empty_array),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              IsOkAndHolds(EqualsJson("[]")));
  EXPECT_THAT(
      ToJson(test_values::Variant(empty_array),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson("[]")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     HeterogeneousVariantArrayIgnoreSetsElementToJsonNull) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(array_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              IsOkAndHolds(EqualsJson("[1, null]")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     HeterogeneousVariantArrayPlaceholderSetsElementPlaceholder) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(int_map_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(array_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      IsOkAndHolds(EqualsJson(R"([1, "Unsupported: MAP<INT64, STRING>"])")));
}

TEST(ToJsonVariantJsonTest, JsonBackedObjectAndArrayUnstringifiedByDefault) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue parsed_json,
      JSONValue::ParseJSONString(
          R"({"id": 9007199254740993, "arr": [1, 9007199254740993, null]})"));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(Value::Json(std::move(parsed_json))),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true),
      IsOkAndHolds(EqualsJson(
          R"({"arr":[1,9007199254740993,null],"id":9007199254740993})")));
}

TEST(ToJsonVariantJsonTest, JsonBackedObjectAndArrayStringifiesWideNumbers) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue parsed_json,
      JSONValue::ParseJSONString(
          R"({"id": 9007199254740993, "arr": [1, 9007199254740993, null]})"));
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(Value::Json(std::move(parsed_json))),
             /*stringify_wide_numbers=*/true, language_options,
             /*canonicalize_zero=*/true),
      IsOkAndHolds(EqualsJson(
          R"({"arr":[1,"9007199254740993",null],"id":"9007199254740993"})")));
}

TEST(ToJsonVariantJsonTest, UnvalidatedJsonStringConvertsToJson) {
  Value unvalidated_json = Value::UnvalidatedJsonString(
      R"({"id": 9007199254740993, "arr": [1, null]})");
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(unvalidated_json),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true),
      IsOkAndHolds(EqualsJson(R"({"arr":[1,null],"id":9007199254740993})")));
}

TEST(ToJsonVariantJsonTest, MalformedUnvalidatedJsonReturnsOutOfRange) {
  Value malformed_json = Value::UnvalidatedJsonString("{invalid");
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(malformed_json),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantJsonTest,
     MalformedUnvalidatedJsonStringifyWideNumbersReturnsOutOfRange) {
  Value malformed_json = Value::UnvalidatedJsonString("{invalid");
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(malformed_json),
                     /*stringify_wide_numbers=*/true, language_options,
                     /*canonicalize_zero=*/true),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantJsonTest,
     JsonNegativeZeroCanonicalizesWhenWideNumbersUnstringified) {
  LanguageOptions language_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(test_values::Variant(Value::Json(JSONValue(-0.0))),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true));
  EXPECT_EQ(output.GetConstRef().ToString(), "0.0");
}

TEST(ToJsonVariantJsonTest,
     JsonNegativeZeroCanonicalizesWhenWideNumbersStringified) {
  LanguageOptions language_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(test_values::Variant(Value::Json(JSONValue(-0.0))),
             /*stringify_wide_numbers=*/true, language_options,
             /*canonicalize_zero=*/true));
  EXPECT_EQ(output.GetConstRef().ToString(), "0.0");
}

TEST(ToJsonVariantNumericTest, DoubleNegativeZeroCanonicalizesToZero) {
  LanguageOptions language_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue output,
      ToJson(test_values::Variant(Value::Double(-0.0)),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true));
  EXPECT_EQ(output.GetConstRef().ToString(), "0.0");
}

TEST(ToJsonVariantNumericTest, WideNumericStringifiedWhenRequested) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(NumericValue wide_num,
                       NumericValue::FromStringStrict("9007199254740993.5"));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(Value::Numeric(wide_num)),
                     /*stringify_wide_numbers=*/true, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(R"("9007199254740993.5")")));
}

TEST(ToJsonVariantNumericTest, WideNumericRoundedByDefault) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(NumericValue wide_num,
                       NumericValue::FromStringStrict("9007199254740993.5"));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(Value::Numeric(wide_num)),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson("9007199254740994")));
}

TEST(ToJsonVariantNumericTest,
     WideNumericStrictNumberParsingReturnsOutOfRange) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(NumericValue wide_num,
                       NumericValue::FromStringStrict("9007199254740993.5"));
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_JSON_STRICT_NUMBER_PARSING);
  EXPECT_THAT(ToJson(test_values::Variant(Value::Numeric(wide_num)),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantNumericTest, WideBigNumericStringifiedWhenRequested) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(BigNumericValue wide_bignum,
                       BigNumericValue::FromStringStrict(
                           "123456789012345678901234567890.123456789"));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(Value::BigNumeric(wide_bignum)),
                     /*stringify_wide_numbers=*/true, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(
                  EqualsJson(R"("123456789012345678901234567890.123456789")")));
}

// TODO: b/554973153 - Update these tests once VariantValueView supports nested
// proto messages and enums.
TEST(ToJsonVariantUnsupportedFieldsTest,
     ProtoWithNestedMessageFailReturnsUnimplemented) {
  const ProtoType* proto_type = test_values::MakeProtoType(
      googlesql_test::RewrappedNullableInt::descriptor());
  googlesql_test::RewrappedNullableInt proto_msg;
  proto_msg.mutable_value()->set_value(42);
  Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(proto_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ProtoWithNestedMessageIgnoreReturnsUnimplemented) {
  const ProtoType* proto_type = test_values::MakeProtoType(
      googlesql_test::RewrappedNullableInt::descriptor());
  googlesql_test::RewrappedNullableInt proto_msg;
  proto_msg.mutable_value()->set_value(42);
  Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(proto_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ProtoWithNestedMessagePlaceholderReturnsUnimplemented) {
  const ProtoType* proto_type = test_values::MakeProtoType(
      googlesql_test::RewrappedNullableInt::descriptor());
  googlesql_test::RewrappedNullableInt proto_msg;
  proto_msg.mutable_value()->set_value(42);
  Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(proto_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::PLACEHOLDER),
      StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     ArrayOfProtoWithNestedMessageIgnoreReturnsUnimplemented) {
  const ProtoType* proto_type = test_values::MakeProtoType(
      googlesql_test::RewrappedNullableInt::descriptor());
  googlesql_test::RewrappedNullableInt proto_msg;
  proto_msg.mutable_value()->set_value(42);
  Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(proto_val)}));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(array_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::IGNORE),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ToJsonVariantNestingTest, DeeplyNestedArrayReturnsResourceExhausted) {
  Value nested = test_values::Variant(Value::Int64(1));
  for (int i = 0; i < kNestingLevelStackCheckThreshold; ++i) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value arr,
                         Value::MakeArray(types::VariantArrayType(), {nested}));
    nested = test_values::Variant(std::move(arr));
  }

  size_t original_bytes = absl::GetFlag(FLAGS_googlesql_enough_stack_bytes);
  absl::Cleanup reset_flag = [original_bytes]() {
    absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, original_bytes);
  };
  absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, 16 * 1024 * 1024);

  LanguageOptions language_options;
  EXPECT_THAT(ToJson(nested, /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              StatusIs(absl::StatusCode::kResourceExhausted,
                       HasSubstr("Out of stack space")));
}

TEST(ToJsonVariantNestingTest, ArrayBelowStackCheckThresholdSucceeds) {
  Value nested = test_values::Variant(Value::Int64(1));
  std::string expected = "1";
  for (int i = 0; i < kNestingLevelStackCheckThreshold - 1; ++i) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value arr,
                         Value::MakeArray(types::VariantArrayType(), {nested}));
    nested = test_values::Variant(std::move(arr));
    expected = absl::StrCat("[", expected, "]");
  }

  size_t original_bytes = absl::GetFlag(FLAGS_googlesql_enough_stack_bytes);
  absl::Cleanup reset_flag = [original_bytes]() {
    absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, original_bytes);
  };
  absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, 16 * 1024 * 1024);

  LanguageOptions language_options;
  absl::StatusOr<JSONValue> result =
      ToJson(nested, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true);
  std::move(reset_flag).Invoke();
  EXPECT_THAT(result, IsOkAndHolds(EqualsJson(expected)));
}

TEST(ToJsonVariantNestingTest, DeeplyNestedObjectReturnsResourceExhausted) {
  Value nested = test_values::Variant(Value::Int64(1));
  for (int i = 0; i < kNestingLevelStackCheckThreshold; ++i) {
    nested = test_values::Variant(test_values::Struct({{"a", nested}}));
  }

  size_t original_bytes = absl::GetFlag(FLAGS_googlesql_enough_stack_bytes);
  absl::Cleanup reset_flag = [original_bytes]() {
    absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, original_bytes);
  };
  absl::SetFlag(&FLAGS_googlesql_enough_stack_bytes, 16 * 1024 * 1024);

  LanguageOptions language_options;
  EXPECT_THAT(ToJson(nested, /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              StatusIs(absl::StatusCode::kResourceExhausted,
                       HasSubstr("Out of stack space")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     VariantEmptyArrayOfUnsupportedTypeFailReturnsEmptyJsonArray) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value empty_array =
      Value::EmptyArray(test_values::MakeArrayType(int_map_val.type()));
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(empty_array),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
              IsOkAndHolds(EqualsJson("[]")));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     BareSqlArrayAndStructWithVariantFailReturnsOutOfRange) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value array_val,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(int_map_val)}));
  Value struct_val =
      test_values::Struct({{"v", test_values::Variant(int_map_val)}});
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(array_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      ToJson(struct_val, /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true, UnsupportedFieldsEnum::FAIL),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ToJsonVariantUnsupportedFieldsTest,
     NonTypeErrorsInVariantArrayAndObjectPropagateUnderIgnoreAndPlaceholder) {
  Value malformed_json = Value::UnvalidatedJsonString("{invalid");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value arr_malformed,
      Value::MakeArray(types::VariantArrayType(),
                       {test_values::Variant(Value::Int64(1)),
                        test_values::Variant(malformed_json)}));
  Value obj_malformed =
      test_values::Struct({{"a", Value::Int64(1)}, {"j", malformed_json}});

  Value nan_val = Value::Double(std::numeric_limits<double>::quiet_NaN());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value arr_nan,
                       Value::MakeArray(types::VariantArrayType(),
                                        {test_values::Variant(Value::Int64(1)),
                                         test_values::Variant(nan_val)}));
  Value obj_nan = test_values::Struct({{"a", Value::Int64(1)}, {"d", nan_val}});

  LanguageOptions language_options;
  for (UnsupportedFieldsEnum::UnsupportedFields mode :
       {UnsupportedFieldsEnum::IGNORE, UnsupportedFieldsEnum::PLACEHOLDER}) {
    EXPECT_THAT(ToJson(test_values::Variant(arr_malformed),
                       /*stringify_wide_numbers=*/false, language_options,
                       /*canonicalize_zero=*/true, mode),
                StatusIs(absl::StatusCode::kOutOfRange));
    EXPECT_THAT(ToJson(test_values::Variant(obj_malformed),
                       /*stringify_wide_numbers=*/false, language_options,
                       /*canonicalize_zero=*/true, mode),
                StatusIs(absl::StatusCode::kOutOfRange));
    EXPECT_THAT(
        ToJson(test_values::Variant(arr_nan), /*stringify_wide_numbers=*/false,
               language_options, /*canonicalize_zero=*/true, mode,
               /*path_as_object=*/false, /*reject_nan_infinity_floats=*/true),
        StatusIs(absl::StatusCode::kOutOfRange));
    EXPECT_THAT(
        ToJson(test_values::Variant(obj_nan), /*stringify_wide_numbers=*/false,
               language_options, /*canonicalize_zero=*/true, mode,
               /*path_as_object=*/false, /*reject_nan_infinity_floats=*/true),
        StatusIs(absl::StatusCode::kOutOfRange));
  }
}

TEST(ToJsonVariantTest, StructWithUnnamedAndCaseDistinctKeysInVariant) {
  Value struct_val = test_values::Struct(
      {{"", Value::Int64(1)}, {"a", Value::Int64(2)}, {"A", Value::Int64(3)}});
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(struct_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(R"({"":1,"a":2,"A":3})")));
}

TEST(ToJsonVariantTest, SqlNullValuesInsideVariantStructAndMap) {
  Value struct_val = test_values::Struct({{"a", Value::NullInt64()}});
  Value map_val = test_values::Map({{Value::String("a"), Value::NullInt64()}});
  LanguageOptions language_options;
  EXPECT_THAT(ToJson(test_values::Variant(struct_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(R"({"a":null})")));
  EXPECT_THAT(ToJson(test_values::Variant(map_val),
                     /*stringify_wide_numbers=*/false, language_options,
                     /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(R"({"a":null})")));
}

TEST(ToJsonVariantTest, ProtoWithUseDefaultsInVariant) {
  const ProtoType* message_with_nulls_type = test_values::MakeProtoType(
      googlesql_test::MessageWithNulls::descriptor());
  googlesql_test::MessageWithNulls proto_unset;
  Value proto_unset_val =
      Value::Proto(message_with_nulls_type, proto_unset.SerializeAsCord());
  LanguageOptions language_options;
  EXPECT_THAT(
      ToJson(test_values::Variant(proto_unset_val),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/true),
      IsOkAndHolds(EqualsJson(R"({"i1":null,"i2":null,"i3":0,"i4":6})")));
}

TEST(ToJsonVariantTest, GraphElementAndGraphPathInVariant) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ELEMENT_DEFINITION_NAME_IN_JSON_RESULT);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value node1,
                       test_values::GraphNode({"graph_name"}, "src_node_id",
                                              {{"p0", Value::String("v0")}},
                                              {"label_1"}, "ElementTable"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Value edge,
      test_values::GraphEdge({"graph_name"}, "id",
                             {{"p0", Value::String("v0")}}, {"label_1"},
                             "ElementTable", "src_node_id", "dst_node_id"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value node2,
                       test_values::GraphNode({"graph_name"}, "dst_node_id",
                                              {{"p0", Value::String("v0")}},
                                              {"label_1"}, "ElementTable"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value path,
                       Value::MakeGraphPath(test_values::MakeGraphPathType(
                                                node1.type()->AsGraphElement(),
                                                edge.type()->AsGraphElement()),
                                            {node1, edge, node2}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue node_json,
      ToJson(test_values::Variant(node1), /*stringify_wide_numbers=*/false,
             language_options, /*canonicalize_zero=*/true));
  EXPECT_TRUE(node_json.GetConstRef().IsObject());
  EXPECT_EQ(node_json.GetConstRef().GetMember("kind").GetString(), "node");
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue path_array,
      ToJson(test_values::Variant(path), /*stringify_wide_numbers=*/false,
             language_options, /*canonicalize_zero=*/true,
             kUnsupportFieldsDefault, /*path_as_object=*/false));
  EXPECT_TRUE(path_array.GetConstRef().IsArray());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue path_object,
      ToJson(test_values::Variant(path), /*stringify_wide_numbers=*/false,
             language_options, /*canonicalize_zero=*/true,
             kUnsupportFieldsDefault, /*path_as_object=*/true));
  EXPECT_TRUE(path_object.GetConstRef().IsObject());
  EXPECT_TRUE(path_object.GetConstRef().HasMember("elements"));
}

TEST(ToJsonVariantNumericTest, WideUint64AndCanonicalizeZeroFalseInVariant) {
  LanguageOptions language_options;
  Value wide_uint64 = test_values::Variant(Value::Uint64(9007199254740993ULL));
  EXPECT_THAT(ToJson(wide_uint64, /*stringify_wide_numbers=*/false,
                     language_options, /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson("9007199254740993")));
  EXPECT_THAT(ToJson(wide_uint64, /*stringify_wide_numbers=*/true,
                     language_options, /*canonicalize_zero=*/true),
              IsOkAndHolds(EqualsJson(R"("9007199254740993")")));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      JSONValue neg_zero,
      ToJson(test_values::Variant(Value::Double(-0.0)),
             /*stringify_wide_numbers=*/false, language_options,
             /*canonicalize_zero=*/false));
  EXPECT_EQ(neg_zero.GetConstRef().ToString(), "-0.0");
}

}  // namespace
}  // namespace functions
}  // namespace googlesql

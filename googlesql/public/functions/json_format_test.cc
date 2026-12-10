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

// Tests for JSON formatting functions.

#include "googlesql/public/functions/json_format.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/compliance/functions_testlib.h"
#include "googlesql/public/functions/date_time_util.h"
#include "googlesql/public/json_value.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/numeric_value.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/pico_time.h"
#include "googlesql/public/timestamp_picos_value.h"
#include "googlesql/public/type.h"
#include "googlesql/public/value.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "googlesql/testing/test_function.h"
#include "googlesql/testing/test_value.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/substitute.h"
#include "absl/time/time.h"
#include "googlesql/base/map_util.h"

namespace googlesql {
namespace functions {
namespace {

using ::testing::HasSubstr;
using ::absl_testing::StatusIs;

TEST(JsonFormatTest, Compliance) {
  const std::vector<FunctionTestCall> tests = GetFunctionTestsToJsonString();

  for (const FunctionTestCall& test : tests) {
    if (std::any_of(test.params.params().begin(), test.params.params().end(),
                    [](const Value& param) { return param.is_null(); })) {
      continue;
    }
    const Value input_value = test.params.param(0);
    const bool pretty_print = test.params.params().size() == 2
                                  ? test.params.param(1).bool_value()
                                  : false;
    SCOPED_TRACE(absl::Substitute("$0('$1', '$2')", test.function_name,
                                  input_value.ShortDebugString(),
                                  pretty_print));

    JsonPrettyPrinter pretty_printer(pretty_print, PRODUCT_INTERNAL);
    JSONParsingOptions json_parsing_options =
        JSONParsingOptions{.canonicalize_zero = true};
    if (googlesql_base::ContainsKey(test.params.required_features(),
                         FEATURE_JSON_STRICT_NUMBER_PARSING)) {
      json_parsing_options.wide_number_mode =
          JSONParsingOptions::WideNumberMode::kExact;
    }
    std::string actual_output;
    auto actual_status = JsonFromValue(input_value, &pretty_printer,
                                       &actual_output, json_parsing_options);

    if (test.params.status().ok()) {
      GOOGLESQL_ASSERT_OK(actual_status);
      EXPECT_EQ(test.params.result().string_value(), actual_output);

      actual_output = "dummy.prefix";
      GOOGLESQL_ASSERT_OK(JsonFromValue(input_value, &pretty_printer, &actual_output,
                              json_parsing_options));
      EXPECT_EQ("dummy.prefix" + test.params.result().string_value(),
                actual_output);
    } else {
      EXPECT_EQ(test.params.status().code(), actual_status.code());
    }
  }
}

TEST(JsonFormatTest, LargeOutput) {
  // Output larger than pretty_printer.max_json_output_size_bytes() is
  // disallowed by JsonFromValue. The output size includes quotes around
  // strings.
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  EXPECT_EQ(kDefaultMaxJsonStringSizeBytes,
            pretty_printer.max_json_output_size_bytes());

  const int64_t max_json_output_size = 10;
  pretty_printer.set_max_json_output_size_bytes(max_json_output_size);
  EXPECT_EQ(max_json_output_size, pretty_printer.max_json_output_size_bytes());

  {
    std::string tmp;
    GOOGLESQL_EXPECT_OK(JsonFromValue(
        values::String(std::string(max_json_output_size - 2, '.')),
        &pretty_printer, &tmp));
  }

  {
    std::string tmp;
    EXPECT_THAT(JsonFromValue(
                    values::String(std::string(max_json_output_size - 1, '.')),
                    &pretty_printer, &tmp),
                StatusIs(absl::StatusCode::kOutOfRange));
  }

  {
    std::string tmp;
    EXPECT_THAT(
        JsonFromValue(
            values::Array(
                types::StringArrayType(),
                {values::String(std::string(max_json_output_size / 2, '.')),
                 values::String(std::string(max_json_output_size / 2, '.'))}),
            &pretty_printer, &tmp),
        StatusIs(absl::StatusCode::kOutOfRange));
  }

  {
    std::string tmp = "....";
    EXPECT_THAT(JsonFromValue(values::String("foobar"), &pretty_printer, &tmp),
                StatusIs(absl::StatusCode::kOutOfRange));

    pretty_printer.set_max_json_output_size_bytes(max_json_output_size * 2);
    tmp = "....";
    GOOGLESQL_EXPECT_OK(JsonFromValue(values::String("foobar"), &pretty_printer, &tmp));
  }
}

void CanonicalizeZeroLegacyTest(Value input_value,
                                const std::string& expected_result_value) {
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  JSONParsingOptions json_parsing_options =
      JSONParsingOptions{.canonicalize_zero = false};
  std::string actual_output;
  auto actual_status = JsonFromValue(input_value, &pretty_printer,
                                     &actual_output, json_parsing_options);

  GOOGLESQL_ASSERT_OK(actual_status);
  actual_output = "dummy.prefix";
  GOOGLESQL_ASSERT_OK(JsonFromValue(input_value, &pretty_printer, &actual_output,
                          json_parsing_options));
  EXPECT_EQ("dummy.prefix" + expected_result_value, actual_output);
}

TEST(JsonFormatTest, CanonicalizeZeroLegacyFloat0Test) {
  CanonicalizeZeroLegacyTest(values::Float(-0.0), "-0");
}

TEST(JsonFormatTest, CanonicalizeZeroLegacyFloatNonZeroTest) {
  CanonicalizeZeroLegacyTest(values::Float(5), "5");
}

TEST(JsonFormatTest, CanonicalizeZeroLegacyDouble0Test) {
  CanonicalizeZeroLegacyTest(values::Double(-0.0), "-0");
}

TEST(JsonFormatTest, CanonicalizeZeroLegacyDoubleNonZeroTest) {
  CanonicalizeZeroLegacyTest(values::Double(5), "5");
}

struct PicosTestCase {
  TimestampPicosValue input;
  std::string expected_output;
};

using PicosTest = ::testing::TestWithParam<PicosTestCase>;

TEST_P(PicosTest, JsonFromTimestamp) {
  const PicosTestCase& test_case = GetParam();
  std::string actual_output;
  auto status = JsonFromTimestamp(test_case.input, &actual_output,
                                  /*quote_output_string=*/false);
  GOOGLESQL_EXPECT_OK(status);
  EXPECT_EQ(actual_output, test_case.expected_output);

  // Test the case when quote_output_string=true.
  actual_output.clear();
  status = JsonFromTimestamp(test_case.input, &actual_output,
                             /*quote_output_string=*/true);
  GOOGLESQL_EXPECT_OK(status);
  std::string expected_quoted_output =
      absl::StrCat("\"", test_case.expected_output, "\"");
  EXPECT_EQ(actual_output, expected_quoted_output);
}

TimestampPicosValue TimestampPicosFromStr(absl::string_view str) {
  // Test cases use consistently same timezone.
  PicoTime pico_time;
  GOOGLESQL_CHECK_OK(functions::ConvertStringToTimestamp(
      str, absl::UTCTimeZone(), /* allow_tz_in_str= */ true, &pico_time));
  return TimestampPicosValue(pico_time);
}

INSTANTIATE_TEST_SUITE_P(
    PicosTestSuite, PicosTest,
    ::testing::ValuesIn<PicosTestCase>({
        {TimestampPicosFromStr("2017-06-25 12:34:56.123456"),
         "2017-06-25T12:34:56.123456Z"},
        {TimestampPicosFromStr("2017-06-25 05:13:00"), "2017-06-25T05:13:00Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.123456789123"),
         "2017-06-25T23:34:56.123456789123Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.12345678912"),
         "2017-06-25T23:34:56.123456789120Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.1234567891"),
         "2017-06-25T23:34:56.123456789100Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.123456789"),
         "2017-06-25T23:34:56.123456789Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.12345678"),
         "2017-06-25T23:34:56.123456780Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.1234567"),
         "2017-06-25T23:34:56.123456700Z"},
        {TimestampPicosFromStr("2017-06-25 23:34:56.123456"),
         "2017-06-25T23:34:56.123456Z"},
        {TimestampPicosFromStr("2017-06-25 12:34:56.12345"),
         "2017-06-25T12:34:56.123450Z"},
        {TimestampPicosFromStr("2017-06-25 12:34:56.123"),
         "2017-06-25T12:34:56.123Z"},
        {TimestampPicosFromStr("2017-06-25 12:34:56.12"),
         "2017-06-25T12:34:56.120Z"},
        {TimestampPicosFromStr("2017-06-25 12:34:56.1"),
         "2017-06-25T12:34:56.100Z"},
        {TimestampPicosFromStr("2017-06-25 12:34:00"), "2017-06-25T12:34:00Z"},
        {TimestampPicosFromStr("2017-06-25 12:00:00"), "2017-06-25T12:00:00Z"},
        {TimestampPicosFromStr("1918-11-11"), "1918-11-11T00:00:00Z"},
        {TimestampPicosFromStr("0001-01-01"), "0001-01-01T00:00:00Z"},
        {TimestampPicosFromStr("9999-12-31 23:59:59.999999999999"),
         "9999-12-31T23:59:59.999999999999Z"},
    }));

struct VariantJsonFormatTestCase {
  std::string test_name;
  Value variant_value;
  bool pretty_print = false;
  std::string expected_output;
};

using JsonFormatVariantParamTest =
    ::testing::TestWithParam<VariantJsonFormatTestCase>;

TEST_P(JsonFormatVariantParamTest, SerializesVariantToJsonString) {
  const VariantJsonFormatTestCase& test_case = GetParam();
  JsonPrettyPrinter pretty_printer(test_case.pretty_print, PRODUCT_INTERNAL);
  JSONParsingOptions json_parsing_options{.canonicalize_zero = true};
  std::string actual_output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(test_case.variant_value, &pretty_printer,
                          &actual_output, json_parsing_options));
  EXPECT_EQ(actual_output, test_case.expected_output);
}

std::vector<VariantJsonFormatTestCase> GetVariantJsonFormatTestCases() {
  Value struct_val =
      test_values::Struct({{"name", Value::String("Alice")},
                           {"joined", Value::Date(20692)}});  // 2026-08-27

  Value dup_struct_val =
      test_values::Struct({{"a", Value::Int64(1)}, {"a", Value::Int64(2)}});
  Value dup_struct_first_null_val =
      test_values::Struct({{"a", Value::NullInt64()}, {"a", Value::Int64(2)}});

  Value string_map_val =
      test_values::Map({{Value::String("banana"), Value::Int64(20)},
                        {Value::String("apple"), Value::Int64(10)}});

  Value array_with_null =
      Value::Array(types::Int64ArrayType(),
                   {Value::Int64(1), Value::Int64(2), Value::NullInt64()});

  const ProtoType* nullable_int_type =
      test_values::MakeProtoType(googlesql_test::NullableInt::descriptor());
  googlesql_test::NullableInt proto_set;
  proto_set.set_value(123);
  Value proto_set_val =
      Value::Proto(nullable_int_type, proto_set.SerializeAsCord());
  googlesql_test::NullableInt proto_unset;
  Value proto_unset_val =
      Value::Proto(nullable_int_type, proto_unset.SerializeAsCord());

  return {
      {
          .test_name = "SqlNullVariantSerializesAsNull",
          .variant_value = Value::NullVariant(),
          .expected_output = "null",
      },
      {
          .test_name = "VariantNull",
          .variant_value = Value::VariantNull(),
          .expected_output = "null",
      },
      {
          .test_name = "JsonNullWrappedInVariant",
          .variant_value = test_values::Variant(Value::Json(JSONValue())),
          .expected_output = "null",
      },
      {
          .test_name = "StructKeysSortedAlphabetically",
          .variant_value = test_values::Variant(struct_val),
          .expected_output = R"({"joined":"2026-08-27","name":"Alice"})",
      },
      {
          .test_name = "StructDuplicateKeysRetainsFirstOccurrence",
          .variant_value = test_values::Variant(dup_struct_val),
          .expected_output = R"({"a":1})",
      },
      {
          .test_name = "StructDuplicateKeysRetainsFirstNull",
          .variant_value = test_values::Variant(dup_struct_first_null_val),
          .expected_output = R"({"a":null})",
      },
      {
          .test_name = "StructPrettyPrint",
          .variant_value = test_values::Variant(struct_val),
          .pretty_print = true,
          .expected_output =
              "{\n  \"joined\": \"2026-08-27\",\n  \"name\": \"Alice\"\n}",
      },
      {
          .test_name = "StructContainingVariantPrettyPrint",
          .variant_value =
              test_values::Struct({{"v", test_values::Variant(struct_val)}}),
          .pretty_print = true,
          .expected_output = "{\n  \"v\": {\n    \"joined\": \"2026-08-27\",\n"
                             "    \"name\": \"Alice\"\n  }\n}",
      },
      {
          .test_name = "StringKeyedMapSerializesAsSortedObject",
          .variant_value = test_values::Variant(string_map_val),
          .expected_output = R"({"apple":10,"banana":20})",
      },
      {
          .test_name = "ArrayWithNullElement",
          .variant_value = test_values::Variant(array_with_null),
          .expected_output = "[1,2,null]",
      },
      {
          .test_name = "ProtoObjectWithSetField",
          .variant_value = test_values::Variant(proto_set_val),
          .expected_output = R"({"value":123})",
      },
      {
          .test_name = "ProtoObjectWithUnsetFieldSerializesAsNull",
          .variant_value = test_values::Variant(proto_unset_val),
          .expected_output = R"({"value":null})",
      },
      {
          .test_name = "WideInt64NotQuotedViaToJsonDelegation",
          .variant_value =
              test_values::Variant(Value::Int64(9007199254740993LL)),
          .expected_output = "9007199254740993",
      },
      {
          .test_name = "NegativeWideInt64NotQuotedViaToJsonDelegation",
          .variant_value =
              test_values::Variant(Value::Int64(-9007199254740993LL)),
          .expected_output = "-9007199254740993",
      },
      {
          .test_name = "WideUint64NotQuotedViaToJsonDelegation",
          .variant_value =
              test_values::Variant(Value::Uint64(9007199254740993ULL)),
          .expected_output = "9007199254740993",
      },
      {
          .test_name = "StructContainingWideIntVariant",
          .variant_value = test_values::Variant(test_values::Struct(
              {{"id",
                test_values::Variant(Value::Int64(9007199254740993LL))}})),
          .expected_output = R"({"id":9007199254740993})",
      },
      {
          .test_name = "NumericValueViaToJsonDelegation",
          .variant_value = test_values::Variant(
              Value::Numeric(NumericValue(9007199254740993LL))),
          .expected_output = "9007199254740993",
      },
      {
          .test_name = "DoubleNaN",
          .variant_value = test_values::Variant(
              Value::Double(std::numeric_limits<double>::quiet_NaN())),
          .expected_output = R"("NaN")",
      },
      {
          .test_name = "DoubleInfinity",
          .variant_value = test_values::Variant(
              Value::Double(std::numeric_limits<double>::infinity())),
          .expected_output = R"("Infinity")",
      },
      {
          .test_name = "DoubleNegInfinity",
          .variant_value = test_values::Variant(
              Value::Double(-std::numeric_limits<double>::infinity())),
          .expected_output = R"("-Infinity")",
      },
  };
}

TEST(JsonFormatVariantTest, StructContainingVariantWideInt64) {
  Value struct_with_variant = test_values::Struct(
      {{"id", test_values::Variant(Value::Int64(9007199254740993LL))}});
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string actual_output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(struct_with_variant, &pretty_printer, &actual_output,
                          JSONParsingOptions{.canonicalize_zero = true}));
  EXPECT_EQ(actual_output, R"({"id":9007199254740993})");
}

TEST(JsonFormatVariantTest, AppendsToNonEmptyOutput) {
  Value variant_val =
      test_values::Variant(test_values::Struct({{"a", Value::Int64(1)}}));
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output = "prefix:";
  GOOGLESQL_ASSERT_OK(JsonFromValue(variant_val, &pretty_printer, &output,
                          JSONParsingOptions{.canonicalize_zero = true}));
  EXPECT_EQ(output, R"(prefix:{"a":1})");
}

TEST(JsonFormatVariantTest, MaxJsonOutputSizeBytesEnforced) {
  Value variant_val = test_values::Variant(
      test_values::Struct({{"long_field_name", Value::Int64(1)}}));
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  pretty_printer.set_max_json_output_size_bytes(5);
  std::string output;
  EXPECT_THAT(JsonFromValue(variant_val, &pretty_printer, &output),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JsonFormatVariantTest, DoubleNegativeZeroCanonicalizesWhenEnabled) {
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(test_values::Variant(Value::Double(-0.0)),
                          &pretty_printer, &output,
                          JSONParsingOptions{.canonicalize_zero = true}));
  EXPECT_EQ(output, "0.0");
}

TEST(JsonFormatVariantTest,
     DoubleNegativeZeroPreservesSignWhenCanonicalizeDisabled) {
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(test_values::Variant(Value::Double(-0.0)),
                          &pretty_printer, &output,
                          JSONParsingOptions{.canonicalize_zero = false}));
  EXPECT_EQ(output, "-0.0");
}

TEST(JsonFormatVariantTest, BigNumericRoundedByDefault) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(BigNumericValue wide_bignum,
                       BigNumericValue::FromStringStrict("9007199254740993.5"));
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(test_values::Variant(Value::BigNumeric(wide_bignum)),
                          &pretty_printer, &output,
                          JSONParsingOptions{.canonicalize_zero = true}));
  EXPECT_EQ(output, "9.007199254740994e+15");
}

TEST(JsonFormatVariantTest, StrictNumberParsingRejectsLossyNumericInVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      NumericValue lossy_numeric,
      NumericValue::FromStringStrict("1234567890123456789.123456789"));
  Value variant_numeric = test_values::Variant(Value::Numeric(lossy_numeric));
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(JsonFromValue(variant_numeric, &pretty_printer, &output,
                            JSONParsingOptions{
                                .wide_number_mode =
                                    JSONParsingOptions::WideNumberMode::kExact,
                                .canonicalize_zero = true}),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JsonFormatVariantTest,
     LanguageOptionsOverloadEnforcesStrictNumberParsingForUnparsedJson) {
  Value unparsed_json = Value::UnvalidatedJsonString("1234567890123456789.5");
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_JSON_STRICT_NUMBER_PARSING);
  std::string output;
  EXPECT_THAT(
      JsonFromValue(unparsed_json, language_options, &pretty_printer, &output),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JsonFormatVariantTest, LanguageOptionsOverloadForwardsCanonicalizeZero) {
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  LanguageOptions language_options;
  std::string output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(test_values::Variant(Value::Double(-0.0)),
                          language_options, &pretty_printer, &output,
                          /*canonicalize_zero=*/true));
  EXPECT_EQ(output, "0.0");
}

TEST(JsonFormatVariantTest,
     StrictNumberParsingRejectsLossyBigNumericInVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(BigNumericValue wide_bignum,
                       BigNumericValue::FromStringStrict("9007199254740993.5"));
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(
      JsonFromValue(
          test_values::Variant(Value::BigNumeric(wide_bignum)), &pretty_printer,
          &output,
          JSONParsingOptions{
              .wide_number_mode = JSONParsingOptions::WideNumberMode::kExact,
              .canonicalize_zero = true}),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JsonFormatVariantTest, ArrayOfVariantMixesNullVariantAndVariantNull) {
  Value array_of_variant =
      test_values::Array({Value::NullVariant(), Value::VariantNull(),
                          test_values::Variant(Value::Int64(1))});
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  GOOGLESQL_ASSERT_OK(JsonFromValue(array_of_variant, &pretty_printer, &output));
  EXPECT_EQ(output, "[null,null,1]");
}

TEST(JsonFormatVariantTest, ArrayOfVariantForwardsLanguageOptions) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      NumericValue lossy_numeric,
      NumericValue::FromStringStrict("1234567890123456789.123456789"));
  Value array_of_variant =
      test_values::Array({test_values::Variant(Value::Numeric(lossy_numeric))});
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_JSON_STRICT_NUMBER_PARSING);
  std::string output;
  EXPECT_THAT(JsonFromValue(array_of_variant, language_options, &pretty_printer,
                            &output),
              StatusIs(absl::StatusCode::kOutOfRange));
}

INSTANTIATE_TEST_SUITE_P(
    VariantJsonFormatTests, JsonFormatVariantParamTest,
    ::testing::ValuesIn(GetVariantJsonFormatTestCases()),
    [](const ::testing::TestParamInfo<VariantJsonFormatTestCase>& info) {
      return info.param.test_name;
    });

TEST(JsonFormatVariantErrorTest, NonStringKeyedMapReturnsOutOfRangeError) {
  TypeFactory type_factory;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Type* int_map_type,
      type_factory.MakeMapType(types::Int64Type(), types::StringType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value int_map_val,
      Value::MakeMap(int_map_type,
                     {{Value::Int64(1), Value::String("apple")}}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value variant_val, Value::Variant(int_map_val));

  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(JsonFromValue(variant_val, &pretty_printer, &output),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("Unsupported type MAP<INT64, STRING> for JSON "
                                 "conversion")));
}

TEST(JsonFormatVariantErrorTest,
     StructContainingUnsupportedVariantReturnsOutOfRangeError) {
  Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("apple")}});
  Value outer_struct =
      test_values::Struct({{"m", test_values::Variant(int_map_val)}});

  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(JsonFromValue(outer_struct, &pretty_printer, &output),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JsonFormatVariantErrorTest, MalformedUnparsedJsonReturnsOutOfRangeError) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value variant_val,
      Value::Variant(Value::UnvalidatedJsonString("{malformed_json")));

  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(JsonFromValue(variant_val, &pretty_printer, &output),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// TODO: b/554973153 - Update once VariantValueView supports nested proto
// messages and enums.
TEST(JsonFormatVariantErrorTest,
     ProtoWithNestedMessageReturnsUnimplementedError) {
  const ProtoType* proto_type = test_values::MakeProtoType(
      googlesql_test::RewrappedNullableInt::descriptor());
  googlesql_test::RewrappedNullableInt proto_msg;
  proto_msg.mutable_value()->set_value(42);
  Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());

  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(
      JsonFromValue(test_values::Variant(proto_val), &pretty_printer, &output),
      StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(JsonFormatVariantErrorTest,
     UnsupportedVariantUsesPrettyPrinterProductModeInError) {
  Value map_val = test_values::Map({{Value::Int64(1), Value::Double(1.5)}});
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_EXTERNAL);
  std::string output;
  EXPECT_THAT(
      JsonFromValue(test_values::Variant(map_val), &pretty_printer, &output),
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr("MAP<INT64, FLOAT64>")));
}

TEST(JsonFormatVariantErrorTest,
     LanguageOptionsOverloadUsesLanguageOptionsProductModeInError) {
  Value map_val = test_values::Map({{Value::Int64(1), Value::Double(1.5)}});
  LanguageOptions language_options;
  language_options.set_product_mode(PRODUCT_EXTERNAL);
  // Deliberately pass a different product_mode on pretty_printer to verify
  // language_options.product_mode() is used consistently across branches.
  JsonPrettyPrinter pretty_printer(/*pretty_print=*/false, PRODUCT_INTERNAL);
  std::string output;
  EXPECT_THAT(
      JsonFromValue(map_val, language_options, &pretty_printer, &output),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("MAP<INT64, FLOAT64>")));
}

}  // namespace
}  // namespace functions
}  // namespace googlesql

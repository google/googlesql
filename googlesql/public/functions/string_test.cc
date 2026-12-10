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

#include "googlesql/public/functions/string.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "googlesql/common/string_search.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/compliance/functions_testlib.h"
#include "googlesql/public/functions/normalize_mode.pb.h"
#include "googlesql/public/type.h"
#include "googlesql/public/type.pb.h"
#include "googlesql/public/value.h"
#include "googlesql/testing/test_function.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/substitute.h"

namespace googlesql {
namespace functions {

using ::testing::_;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using testing::HasSubstr;
using ::testing::IsEmpty;
using absl_testing::StatusIs;

namespace {

template <typename OutType, typename FunctionType, typename... Args>
bool EvaluateFunction(FunctionType function, Args&&... args, OutType* out,
                      absl::Status* status) {
  if constexpr (std::is_invocable_v<decltype(function), Args..., OutType*,
                                    absl::Status*>) {
    return function(args..., out, status);
  } else {
    *status = function(args..., out);
    return status->ok();
  }
}

template <typename OutType, typename FunctionType, class... Args>
void TestFunction(FunctionType function, const QueryParamsWithResult& param,
                  Args... args) {
  OutType out;
  absl::Status status;
  bool evaluation_result = EvaluateFunction<OutType, FunctionType, Args...>(
      function, std::forward<Args>(args)..., &out, &status);
  EXPECT_EQ(evaluation_result, param.status().ok());
  if (param.status().ok()) {
    EXPECT_EQ(absl::OkStatus(), status);
    EXPECT_TRUE(param.result().Equals(Value::Make<OutType>(out)))
        << "Expected: " << param.result() << "\n"
        << "Actual: " << out << "\n";
  } else if (!param.status().message().empty()) {
    // If an error message is provided, it means we want to test the exact
    // message instead of a binary success/failure.
    EXPECT_EQ(param.status(), status);
  } else {
    EXPECT_NE(absl::OkStatus(), status) << "Unexpected value: " << out;
  }
}

template <typename ElementType, typename FunctionType, class... Args>
void TestArrayFunction(FunctionType function,
                       const QueryParamsWithResult& param, Args... args) {
  std::vector<ElementType> out;
  absl::Status status;
  bool evaluation_result =
      EvaluateFunction<std::vector<ElementType>, FunctionType, Args...>(
          function, std::forward<Args>(args)..., &out, &status);
  EXPECT_EQ(evaluation_result, param.status().ok());
  Value array_value;
  if (status.ok()) {
    std::vector<Value> elements;
    for (const auto& v : out) {
      elements.push_back(Value::Make(v));
    }
    array_value = values::Array(param.result().type()->AsArray(), elements);
  }
  if (param.status().ok()) {
    GOOGLESQL_ASSERT_OK(status);
    EXPECT_TRUE(param.result().Equals(array_value))
        << "Expected: " << param.result() << "\n"
        << "Actual: " << array_value << "\n";
  } else {
    EXPECT_NE(absl::OkStatus(), status) << "Unexpected value: " << array_value;
  }
}

template <typename OutType, typename FunctionType, class... Args>
void TestStringFunction(FunctionType function,
                        const QueryParamsWithResult& param, Args... args) {
  OutType out;
  absl::Status status;
  bool evaluation_result = EvaluateFunction<OutType, FunctionType, Args...>(
      function, std::forward<Args>(args)..., &out, &status);
  EXPECT_EQ(evaluation_result, param.status().ok());
  if (param.status().ok()) {
    EXPECT_EQ(absl::OkStatus(), status);
    EXPECT_TRUE(param.result().Equals(Value::String(out)))
        << "Expected: " << param.result() << "\n"
        << "Actual: '" << out << "'\n";
  } else if (!param.status().message().empty()) {
    // If an error message is provided, it means we want to test the exact
    // message instead of a binary success/failure.
    EXPECT_EQ(param.status(), status);
  } else {
    EXPECT_NE(absl::OkStatus(), status) << "Unexpected value: " << out;
  }
}

template <typename OutType, typename FunctionType, class... Args>
void TestBytesFunction(FunctionType function,
                       const QueryParamsWithResult& param, Args... args) {
  OutType out;
  absl::Status status;
  bool evaluation_result = EvaluateFunction<OutType, FunctionType, Args...>(
      function, std::forward<Args>(args)..., &out, &status);
  EXPECT_EQ(evaluation_result, param.status().ok());
  if (param.status().ok()) {
    EXPECT_EQ(absl::OkStatus(), status);
    EXPECT_TRUE(param.result().Equals(Value::Bytes(out)))
        << "Expected: " << param.result() << "\n"
        << "Actual: " << out << "\n";
  } else {
    EXPECT_NE(absl::OkStatus(), status) << "Unexpected value: " << out;
  }
}

typedef testing::TestWithParam<FunctionTestCall> StringTemplateTest;
TEST_P(StringTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  const std::vector<Value>& args = param.params.params();
  for (const Value& arg : args) {
    // Ignore tests with null arguments.
    if (arg.is_null()) return;
  }
  if (function == "strpos") {
    if (args[0].type_kind() == TYPE_STRING) {
      TestFunction<int64_t>(&StrposUtf8, param.params, args[0].string_value(),
                            args[1].string_value());
    } else {
      TestFunction<int64_t>(&StrposBytes, param.params, args[0].bytes_value(),
                            args[1].bytes_value());
    }
  } else if (function == "length") {
    if (args[0].type_kind() == TYPE_STRING) {
      TestFunction<int64_t>(&LengthUtf8, param.params, args[0].string_value());
    } else {
      TestFunction<int64_t>(&LengthBytes, param.params, args[0].bytes_value());
    }
  } else if (function == "starts_with") {
    if (args[0].type_kind() == TYPE_STRING) {
      TestFunction<bool>(&StartsWithUtf8, param.params, args[0].string_value(),
                         args[1].string_value());
    } else {
      TestFunction<bool>(&StartsWithBytes, param.params, args[0].bytes_value(),
                         args[1].bytes_value());
    }
  } else if (function == "ends_with") {
    if (args[0].type_kind() == TYPE_STRING) {
      TestFunction<bool>(&EndsWithUtf8, param.params, args[0].string_value(),
                         args[1].string_value());
    } else {
      TestFunction<bool>(&EndsWithBytes, param.params, args[0].bytes_value(),
                         args[1].bytes_value());
    }
  } else if (function == "trim") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<absl::string_view>(&TrimBytes, param.params,
                                           args[0].bytes_value(),
                                           args[1].bytes_value());
    } else if (args.size() == 2) {
      TestStringFunction<absl::string_view>(&TrimUtf8, param.params,
                                            args[0].string_value(),
                                            args[1].string_value());
    } else {
      TestStringFunction<absl::string_view>(&TrimSpacesUtf8, param.params,
                                            args[0].string_value());
    }
  } else if (function == "ltrim") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<absl::string_view>(&LeftTrimBytes, param.params,
                                           args[0].bytes_value(),
                                           args[1].bytes_value());
    } else if (args.size() == 2) {
      TestStringFunction<absl::string_view>(&LeftTrimUtf8, param.params,
                                            args[0].string_value(),
                                            args[1].string_value());
    } else {
      TestStringFunction<absl::string_view>(&LeftTrimSpacesUtf8, param.params,
                                            args[0].string_value());
    }
  } else if (function == "rtrim") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<absl::string_view>(&RightTrimBytes, param.params,
                                           args[0].bytes_value(),
                                           args[1].bytes_value());
    } else if (args.size() == 2) {
      TestStringFunction<absl::string_view>(&RightTrimUtf8, param.params,
                                            args[0].string_value(),
                                            args[1].string_value());
    } else {
      TestStringFunction<absl::string_view>(&RightTrimSpacesUtf8, param.params,
                                            args[0].string_value());
    }
  } else if (function == "left") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<absl::string_view>(&LeftBytes, param.params,
                                           args[0].bytes_value(),
                                           args[1].int64_value());
    } else {
      TestStringFunction<absl::string_view>(&LeftUtf8, param.params,
                                            args[0].string_value(),
                                            args[1].int64_value());
    }
  } else if (function == "right") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<absl::string_view>(&RightBytes, param.params,
                                           args[0].bytes_value(),
                                           args[1].int64_value());
    } else {
      TestStringFunction<absl::string_view>(&RightUtf8, param.params,
                                            args[0].string_value(),
                                            args[1].int64_value());
    }
  } else if (function == "substr" || function == "substring") {
    if (args[0].type_kind() == TYPE_BYTES) {
      if (args.size() == 2) {
        TestBytesFunction<absl::string_view>(&SubstrBytes, param.params,
                                             args[0].bytes_value(),
                                             args[1].int64_value());
      } else {
        TestBytesFunction<absl::string_view>(
            &SubstrWithLengthBytes, param.params, args[0].bytes_value(),
            args[1].int64_value(), args[2].int64_value());
      }
    } else {
      if (args.size() == 2) {
        TestStringFunction<absl::string_view>(&SubstrUtf8, param.params,
                                              args[0].string_value(),
                                              args[1].int64_value());
      } else {
        TestStringFunction<absl::string_view>(
            &SubstrWithLengthUtf8, param.params, args[0].string_value(),
            args[1].int64_value(), args[2].int64_value());
      }
    }
  } else if (function == "upper" || function == "ucase") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<std::string>(&UpperBytes, param.params,
                                     args[0].bytes_value());
    } else {
      auto upper_function = [](absl::string_view str, std::string* out,
                               absl::Status* error) {
        return UpperUtf8(str, out, error);
      };
      TestStringFunction<std::string>(upper_function, param.params,
                                      args[0].string_value());
    }
  } else if (function == "lower" || function == "lcase") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<std::string>(&LowerBytes, param.params,
                                     args[0].bytes_value());
    } else {
      auto lower_function = [](absl::string_view str, std::string* out,
                               absl::Status* error) {
        return LowerUtf8(str, out, error);
      };
      TestStringFunction<std::string>(lower_function, param.params,
                                      args[0].string_value());
    }
  } else if (function == "replace") {
    if (args[0].type_kind() == TYPE_BYTES) {
      TestBytesFunction<std::string>(
          &ReplaceBytes, param.params, args[0].bytes_value(),
          args[1].bytes_value(), args[2].bytes_value());
    } else {
      TestStringFunction<std::string>(
          &ReplaceUtf8, param.params, args[0].string_value(),
          args[1].string_value(), args[2].string_value());
    }
  } else if (function == "safe_convert_bytes_to_string") {
    TestStringFunction<std::string>(&SafeConvertBytes, param.params,
                                    args[0].bytes_value());
  }
}

TEST(FromHex, Bytes) {
  std::string out;
  absl::Status error;
  EXPECT_TRUE(FromHex("aaa", &out, &error));
  EXPECT_EQ(out, "\x0a\xaa");
  GOOGLESQL_EXPECT_OK(error);
}

TEST(TestSoundex, Raw) {
  std::string out;
  absl::Status error;
  EXPECT_TRUE(Soundex("\x80", &out, &error));
  EXPECT_EQ(out, "");
  GOOGLESQL_EXPECT_OK(error);
}

TEST(TestFirstCharOfStringToAscii, Raw) {
  int64_t out;
  absl::Status error;
  EXPECT_FALSE(FirstCharOfStringToASCII("\uFFFF", &out, &error));
  EXPECT_TRUE(FirstByteOfBytesToASCII("\uFFFF", &out, &error));
  EXPECT_EQ(out, int64_t{239});
}

TEST(SafeConvertBytes, Capacity) {
  std::string out;
  absl::Status error;

  // 20 valid characters + trailing invalid one.
  EXPECT_TRUE(SafeConvertBytes("abcde12345abcde12345\xff", &out, &error));
  GOOGLESQL_EXPECT_OK(error);
  const int required_capacity = 20 + 3;
  EXPECT_GE(out.capacity(), required_capacity);
  EXPECT_LT(out.capacity(), 2 * required_capacity);
}

INSTANTIATE_TEST_SUITE_P(String, StringTemplateTest,
                         testing::ValuesIn(GetFunctionTestsString()));

typedef testing::TestWithParam<FunctionTestCall> StringOctetLengthTest;
TEST_P(StringOctetLengthTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  if (args[0].is_null()) return;
  if (args[0].type_kind() == TYPE_STRING) {
    TestFunction<int64_t>(&LengthBytes, param.params, args[0].string_value());
  } else {
    TestFunction<int64_t>(&LengthBytes, param.params, args[0].bytes_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, StringOctetLengthTest,
                         testing::ValuesIn(GetFunctionTestsOctetLength()));

typedef testing::TestWithParam<FunctionTestCall> StringASCIITest;
TEST_P(StringASCIITest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  if (args[0].is_null()) return;
  if (args[0].type_kind() == TYPE_STRING) {
    TestFunction<int64_t>(&FirstCharOfStringToASCII, param.params,
                          args[0].string_value());
  } else {
    TestFunction<int64_t>(&FirstByteOfBytesToASCII, param.params,
                          args[0].bytes_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, StringASCIITest,
                         testing::ValuesIn(GetFunctionTestsAscii()));

typedef testing::TestWithParam<FunctionTestCall> StringUnicodeTest;
TEST_P(StringUnicodeTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  if (args[0].is_null()) return;
  TestFunction<int64_t>(&FirstCharToCodePoint, param.params,
                        args[0].string_value());
}

INSTANTIATE_TEST_SUITE_P(String, StringUnicodeTest,
                         testing::ValuesIn(GetFunctionTestsUnicode()));

typedef testing::TestWithParam<FunctionTestCall> StringCHRTest;
TEST_P(StringCHRTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  if (args[0].is_null()) return;
  TestStringFunction<std::string>(&CodePointToString, param.params,
                                  args[0].int64_value());
}

INSTANTIATE_TEST_SUITE_P(String, StringCHRTest,
                         testing::ValuesIn(GetFunctionTestsChr()));

typedef testing::TestWithParam<FunctionTestCall> InstrTemplateTest;
TEST_P(InstrTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  for (const Value& arg : args) {
    // Ignore tests with null arguments.
    if (arg.is_null()) return;
  }
  int64_t pos = 1;
  int64_t occurrence = 1;
  if (args.size() >= 3) pos = args[2].int64_value();
  if (args.size() == 4) occurrence = args[3].int64_value();

  if (args[0].type_kind() == TYPE_STRING) {
    TestFunction<int64_t>(&StrPosOccurrenceUtf8, param.params,
                          args[0].string_value(), args[1].string_value(), pos,
                          occurrence);
  } else {
    TestFunction<int64_t>(&StrPosOccurrenceBytes, param.params,
                          args[0].bytes_value(), args[1].bytes_value(), pos,
                          occurrence);
  }
}

INSTANTIATE_TEST_SUITE_P(String1, InstrTemplateTest,
                         testing::ValuesIn(GetFunctionTestsInstr1()));

INSTANTIATE_TEST_SUITE_P(String2, InstrTemplateTest,
                         testing::ValuesIn(GetFunctionTestsInstr2()));

INSTANTIATE_TEST_SUITE_P(String3, InstrTemplateTest,
                         testing::ValuesIn(GetFunctionTestsInstr3()));

INSTANTIATE_TEST_SUITE_P(String4, InstrTemplateTest,
                         testing::ValuesIn(GetFunctionTestsInstrNoCollator()));

typedef testing::TestWithParam<FunctionTestCall> StringSoundexTemplateTest;
TEST_P(StringSoundexTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  // Ignore tests with null arguments.
  if (args[0].is_null()) return;
  TestStringFunction<std::string>(&Soundex, param.params,
                                  args[0].string_value());
}

INSTANTIATE_TEST_SUITE_P(String, StringSoundexTemplateTest,
                         testing::ValuesIn(GetFunctionTestsSoundex()));

typedef testing::TestWithParam<FunctionTestCall> StringTranslateTemplateTest;
TEST_P(StringTranslateTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  for (const Value& arg : args) {
    // Ignore tests with null arguments.
    if (arg.is_null()) return;
  }
  if (args[0].type_kind() == TYPE_STRING) {
    TestStringFunction<std::string>(
        &TranslateUtf8, param.params, args[0].string_value(),
        args[1].string_value(), args[2].string_value());
  } else {
    TestBytesFunction<std::string>(
        &TranslateBytes, param.params, args[0].bytes_value(),
        args[1].bytes_value(), args[2].bytes_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, StringTranslateTemplateTest,
                         testing::ValuesIn(GetFunctionTestsTranslate()));

typedef testing::TestWithParam<FunctionTestCall> StringInitCapTemplateTest;
TEST_P(StringInitCapTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::vector<Value>& args = param.params.params();
  for (const Value& arg : args) {
    // Ignore tests with null arguments.
    if (arg.is_null()) return;
  }
  if (args.size() == 2) {
    TestStringFunction<std::string>(&InitialCapitalize, param.params,
                                    args[0].string_value(),
                                    args[1].string_value());
  } else {
    TestStringFunction<std::string>(&InitialCapitalizeDefault, param.params,
                                    args[0].string_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, StringInitCapTemplateTest,
                         testing::ValuesIn(GetFunctionTestsInitCap()));

TEST(SubstrWithLength, Utf8) {
  absl::Status error;
  absl::string_view out;
  EXPECT_TRUE(SubstrWithLengthUtf8("ЩФБШ", -5, 3, &out, &error));
  EXPECT_EQ(out, "ЩФБ");
}

TEST(Replace, HandleExplodingStringLength) {
  absl::Status error;
  std::string generation0 = "22222222";
  // Generation 1: 8 -> 8^2 (64)
  std::string generation1;
  EXPECT_TRUE(ReplaceUtf8(generation0, "2", generation0, &generation1, &error));
  // Generation 2: 64 -> 64^2 (4k)
  std::string generation2;
  EXPECT_TRUE(ReplaceUtf8(generation1, "2", generation1, &generation2, &error));
  // Generation 2: 4k -> 4k^2 (16m) TOO BIG
  std::string generation3;
  EXPECT_FALSE(
      ReplaceUtf8(generation2, "2", generation2, &generation3, &error));
}

// While Substr (and friends) make no guarantees on behavior in the face of
// invalid UTF, there isn't really a 'correct' answer for doing position
// substrings of invalid characters (does each invalid byte count as a bad
// codepoints? Do we respect whatever byte-encoding is in there? Do we just
// let ICU make a determination?).
TEST(SubstrWithLength, BadUtf8) {
  absl::Status error;
  absl::string_view out;
  // There is bad utf, but we don't need to traverse it, so it should work.
  EXPECT_TRUE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", 1, 1, &out, &error));
  EXPECT_EQ(out, "𐍈");

  // There is bad utf, but we don't need to traverse it, so it should work.
  EXPECT_TRUE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", -1, 1, &out, &error));
  EXPECT_EQ(out, "𐍈");

  // We must traverse bad utf to return the result
  // (indeed, the bad-utf is in the result).
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", 1, 2, &out, &error));
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", 2, 2, &out, &error));

  // We must traverse bad utf to return the result
  // (indeed, the bad-utf is in the result).
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", -2, 1, &out, &error));
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", -2, 2, &out, &error));

  // Although the expected substring is valid utf, we cannot figure that out
  // without traversing invalid utf-8.
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", 5, 1, &out, &error));
  EXPECT_FALSE(SubstrWithLengthUtf8("𐍈\xf0\x90\x8d𐍈", -5, 1, &out, &error));
}

void TestUtf8Trimmer(const Utf8Trimmer& trimmer, absl::string_view input,
                     absl::string_view expected_ltrim,
                     absl::string_view expected_rtrim,
                     absl::string_view expected_trim) {
  absl::Status error;
  absl::string_view ltrim_out;
  EXPECT_TRUE(trimmer.TrimLeft(input, &ltrim_out, &error));
  GOOGLESQL_EXPECT_OK(error);
  EXPECT_EQ(expected_ltrim, ltrim_out);

  absl::string_view rtrim_out;
  EXPECT_TRUE(trimmer.TrimRight(input, &rtrim_out, &error));
  GOOGLESQL_EXPECT_OK(error);
  EXPECT_EQ(expected_rtrim, rtrim_out);

  absl::string_view trim_out;
  EXPECT_TRUE(trimmer.Trim(input, &trim_out, &error));
  GOOGLESQL_EXPECT_OK(error);
  EXPECT_EQ(expected_trim, trim_out);
}

void ExpectUtf8TrimmerError(const Utf8Trimmer& trimmer,
                            absl::string_view input) {
  absl::string_view out;

  absl::Status error;
  EXPECT_FALSE(trimmer.TrimLeft(input, &out, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange));
  error = absl::OkStatus();

  EXPECT_FALSE(trimmer.TrimRight(input, &out, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange));
  error = absl::OkStatus();

  EXPECT_FALSE(trimmer.Trim(input, &out, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(Trim, Utf8) {
  // Ill formed strings is undefined behavior, so this can change, however, we
  // want to test current behavior to validate it is the current 'expected'
  // behavior (i.e. we don't investigate the string at all in this case).
  constexpr absl::string_view kIllFormed = "\xA4";

  // Use of trimmer uninitialized, should trim nothing.
  Utf8Trimmer trimmer;
  absl::Status error;

  TestUtf8Trimmer(trimmer, "", "", "", "");
  TestUtf8Trimmer(trimmer, "abc", "abc", "abc", "abc");
  TestUtf8Trimmer(trimmer, "бч", "бч", "бч", "бч");
  TestUtf8Trimmer(trimmer, "\ufffd", "\ufffd", "\ufffd", "\ufffd");
  TestUtf8Trimmer(trimmer, kIllFormed, kIllFormed, kIllFormed, kIllFormed);

  // Use of trimmer with nothing in the character set.
  EXPECT_TRUE(trimmer.Initialize("", &error));
  GOOGLESQL_EXPECT_OK(error);
  TestUtf8Trimmer(trimmer, "", "", "", "");
  TestUtf8Trimmer(trimmer, "abc", "abc", "abc", "abc");
  TestUtf8Trimmer(trimmer, "бч", "бч", "бч", "бч");
  TestUtf8Trimmer(trimmer, "\ufffd", "\ufffd", "\ufffd", "\ufffd");
  TestUtf8Trimmer(trimmer, kIllFormed, kIllFormed, kIllFormed, kIllFormed);

  // Use of trimmer explicitly initialized with the unicode replacement
  // character.
  EXPECT_TRUE(trimmer.Initialize("\ufffd", &error));
  GOOGLESQL_EXPECT_OK(error);
  TestUtf8Trimmer(trimmer, "", "", "", "");
  TestUtf8Trimmer(trimmer, "abc", "abc", "abc", "abc");
  TestUtf8Trimmer(trimmer, "\ufffdб\ufffdч\ufffd", "б\ufffdч\ufffd",
                  "\ufffdб\ufffdч", "б\ufffdч");
  TestUtf8Trimmer(trimmer, "\ufffda\ufffda\ufffd", "a\ufffda\ufffd",
                  "\ufffda\ufffda", "a\ufffda");
  ExpectUtf8TrimmerError(trimmer, kIllFormed);

  // Make sure duplicates work.
  EXPECT_TRUE(trimmer.Initialize("бб", &error));
  GOOGLESQL_EXPECT_OK(error);
  TestUtf8Trimmer(trimmer, "", "", "", "");
  TestUtf8Trimmer(trimmer, "abc", "abc", "abc", "abc");
  TestUtf8Trimmer(trimmer, "бч", "ч", "бч", "ч");

  // Test complex repeats
  EXPECT_TRUE(trimmer.Initialize("abcabc", &error));
  GOOGLESQL_EXPECT_OK(error);
  TestUtf8Trimmer(trimmer, "", "", "", "");
  TestUtf8Trimmer(trimmer, "abc", "", "", "");
  TestUtf8Trimmer(trimmer, "бч", "бч", "бч", "бч");
  // It is undefined behavior what we chose to do on ill formed strings, in this
  // case, we don't detect that we have an ill formed string.
  TestUtf8Trimmer(trimmer, kIllFormed, kIllFormed, kIllFormed, kIllFormed);
}

TEST(Split, Utf8) {
  absl::Status error;
  std::vector<std::string> result;

  // Only ASCII characters.
  EXPECT_TRUE(SplitUtf8("a,b", ",", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("a", "b"));
  EXPECT_TRUE(SplitBytes("a,b", ",", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("a", "b"));

  // Empty delimiter.
  EXPECT_TRUE(SplitUtf8("ab", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("a", "b"));
  EXPECT_TRUE(SplitBytes("ab", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("a", "b"));

  // Empty input with any delimiter.
  EXPECT_TRUE(SplitUtf8("", "a", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));
  EXPECT_TRUE(SplitBytes("", "a", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));

  // Empty string represented as string_view which is different from
  // string_view("", 0)
  EXPECT_TRUE(SplitUtf8(absl::string_view(), "a", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));
  EXPECT_TRUE(SplitBytes(absl::string_view(), "a", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));

  // Empty delimiter and empty input produces single element.
  EXPECT_TRUE(SplitUtf8("", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));
  EXPECT_TRUE(SplitBytes("", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre(""));

  // UTF8 string, ASCII delimiter.
  EXPECT_TRUE(SplitUtf8("чижик пыжик", " ", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("чижик", "пыжик"));
  EXPECT_TRUE(SplitBytes("чижик пыжик", " ", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("чижик", "пыжик"));

  // UTF8 string, UTF8 delimiter.
  EXPECT_TRUE(SplitUtf8("абракадабра", "абр", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("", "акад", "а"));
  EXPECT_TRUE(SplitBytes("абракадабра", "абр", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("", "акад", "а"));

  // UTF8 string with Hindi matras, empty delimiter. Matra looks like a single
  // character, but is combination of consonant and vowel - 2 UTF8 characters.
  EXPECT_TRUE(SplitUtf8("विभि", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("व", "ि", "भ", "ि"));
  // Bytes version just breaks into bytes.
  EXPECT_TRUE(SplitBytes("विभि", "", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAreArray(
                          {"\xE0", "\xA4", "\xB5", "\xE0", "\xA4", "\xBF",
                           "\xE0", "\xA4", "\xAD", "\xE0", "\xA4", "\xBF"}));

  // UTF8 string with Hindi vowel qualifiers same in delimiter.
  EXPECT_TRUE(SplitUtf8("विभिवि", "भि", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("वि", "वि"));
  EXPECT_TRUE(SplitBytes("विभिवि", "भि", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("वि", "वि"));

  // UTF8 string with invalid UTF8 delimiter fails.
  EXPECT_FALSE(SplitUtf8("विभि", "\xA4", &result, &error));
  EXPECT_THAT(
      error,
      StatusIs(_,
               HasSubstr(
                   "Delimiter in SPLIT function is not a valid UTF-8 string")));
  // But bytes version doesn't care.
  EXPECT_TRUE(SplitBytes("विभि", "\xA4", &result, &error));
  EXPECT_THAT(result, ::testing::ElementsAre("\xE0", "\xB5\xE0", "\xBF\xE0",
                                             "\xAD\xE0", "\xBF"));
}

typedef testing::TestWithParam<FunctionTestCall> NormalizeStringTemplateTest;
TEST_P(NormalizeStringTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  const std::vector<Value>& args = param.params.params();
  for (const Value& arg : args) {
    // Ignore tests with null arguments.
    if (arg.is_null()) return;
  }
  NormalizeMode mode = NormalizeMode::NFC;
  if (args.size() == 2) {
    ABSL_CHECK_EQ(googlesql::TypeKind::TYPE_ENUM, args[1].type_kind());
    mode = static_cast<NormalizeMode>(args[1].enum_value());
  }
  if (function == "normalize") {
    TestStringFunction<std::string>(&Normalize, param.params,
                                    args[0].string_value(), mode,
                                    false /* is_casefold */);
  } else if (function == "normalize_and_casefold") {
    TestStringFunction<std::string>(&Normalize, param.params,
                                    args[0].string_value(), mode,
                                    true /* is_casefold */);
  }
}

INSTANTIATE_TEST_SUITE_P(String, NormalizeStringTemplateTest,
                         testing::ValuesIn(GetFunctionTestsNormalize()));

TEST(Normalize, InvalidNormalizeMode) {
  std::string out;
  absl::Status error;
  EXPECT_FALSE(
      Normalize("abc", static_cast<NormalizeMode>(10), true, &out, &error));
  EXPECT_THAT(error,
              StatusIs(_, HasSubstr("A valid normalize mode is required")));
}

TEST(Normalize, InvalidUtf8Input) {
  std::string out;
  absl::Status error;
// Verifies that invalid UTF-8 chars in the input are replaced with U+FFFD
// during normalization.
#define U_FFFD "\xef\xbf\xbd"
  for (int mode = NormalizeMode::NFC; mode < NormalizeMode_ARRAYSIZE; ++mode) {
    out.clear();
    EXPECT_TRUE(Normalize("abcABC\xc2", static_cast<NormalizeMode>(mode),
                          false /* is_casefold */, &out, &error));
    EXPECT_EQ("abcABC" U_FFFD, out);
    out.clear();
    EXPECT_TRUE(Normalize("abcABC\xc2", static_cast<NormalizeMode>(mode),
                          true /* is_casefold */, &out, &error));
    EXPECT_EQ("abcabc" U_FFFD, out);
  }
#undef U_FFFD
}

typedef testing::TestWithParam<FunctionTestCall> Base64StringTemplateTest;
TEST_P(Base64StringTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  const Value arg = param.params.param(0);
  // Ignore tests with null input.
  if (arg.is_null()) return;
  if (function == "to_base64") {
    TestStringFunction<std::string>(&ToBase64, param.params, arg.bytes_value());
  } else if (function == "from_base64") {
    TestBytesFunction<std::string>(&FromBase64, param.params,
                                   arg.string_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, Base64StringTemplateTest,
                         testing::ValuesIn(GetFunctionTestsBase64()));

typedef testing::TestWithParam<FunctionTestCall> HexStringTemplateTest;
TEST_P(HexStringTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  const Value arg = param.params.param(0);
  // Ignore tests with null input.
  if (arg.is_null()) return;
  if (function == "to_hex") {
    TestStringFunction<std::string>(&ToHex, param.params, arg.bytes_value());
  } else if (function == "from_hex") {
    TestBytesFunction<std::string>(&FromHex, param.params, arg.string_value());
  }
}

INSTANTIATE_TEST_SUITE_P(String, HexStringTemplateTest,
                         testing::ValuesIn(GetFunctionTestsHex()));

typedef testing::TestWithParam<FunctionTestCall> PaddingTest;
TEST_P(PaddingTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  ASSERT_TRUE(function == "lpad_bytes" || function == "lpad_string" ||
              function == "rpad_bytes" || function == "rpad_string");
  ASSERT_LE(param.params.num_params(), 3);

  if (function == "lpad_bytes") {
    if (param.params.num_params() == 3) {
      TestStringFunction<std::string>(&LeftPadBytes, param.params,
                                      param.params.param(0).bytes_value(),
                                      param.params.param(1).int64_value(),
                                      param.params.param(2).bytes_value());

    } else {
      TestStringFunction<std::string>(&LeftPadBytesDefault, param.params,
                                      param.params.param(0).bytes_value(),
                                      param.params.param(1).int64_value());
    }
  } else if (function == "lpad_string") {
    if (param.params.num_params() == 3) {
      TestStringFunction<std::string>(&LeftPadUtf8, param.params,
                                      param.params.param(0).string_value(),
                                      param.params.param(1).int64_value(),
                                      param.params.param(2).string_value());
    } else {
      TestStringFunction<std::string>(&LeftPadUtf8Default, param.params,
                                      param.params.param(0).string_value(),
                                      param.params.param(1).int64_value());
    }
  } else if (function == "rpad_bytes") {
    if (param.params.num_params() == 3) {
      TestStringFunction<std::string>(&RightPadBytes, param.params,
                                      param.params.param(0).bytes_value(),
                                      param.params.param(1).int64_value(),
                                      param.params.param(2).bytes_value());
    } else {
      TestStringFunction<std::string>(&RightPadBytesDefault, param.params,
                                      param.params.param(0).bytes_value(),
                                      param.params.param(1).int64_value());
    }
  } else if (function == "rpad_string") {
    if (param.params.num_params() == 3) {
      TestStringFunction<std::string>(&RightPadUtf8, param.params,
                                      param.params.param(0).string_value(),
                                      param.params.param(1).int64_value(),
                                      param.params.param(2).string_value());

    } else {
      TestStringFunction<std::string>(&RightPadUtf8Default, param.params,
                                      param.params.param(0).string_value(),
                                      param.params.param(1).int64_value());
    }
  }
}
INSTANTIATE_TEST_SUITE_P(String, PaddingTest,
                         testing::ValuesIn(GetFunctionTestsPadding()));

typedef testing::TestWithParam<FunctionTestCall> RepeatTest;
TEST_P(RepeatTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  ASSERT_EQ(function, "repeat");

  TestStringFunction<std::string>(&Repeat, param.params,
                                  param.params.param(0).type()->IsBytes()
                                      ? param.params.param(0).bytes_value()
                                      : param.params.param(0).string_value(),
                                  param.params.param(1).int64_value());
}
INSTANTIATE_TEST_SUITE_P(String, RepeatTest,
                         testing::ValuesIn(GetFunctionTestsRepeat()));

typedef testing::TestWithParam<FunctionTestCall> ReverseTest;
TEST_P(ReverseTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  ASSERT_EQ(function, "reverse");

  const Value& value = param.params.param(0);
  if (value.is_null()) {
    return;
  }
  const Type* input_type = value.type();
  if (input_type->IsBytes()) {
    TestBytesFunction<std::string>(&ReverseBytes, param.params,
                                   value.bytes_value());
  } else if (input_type->IsString()) {
    TestStringFunction<std::string>(&ReverseUtf8, param.params,
                                    value.string_value());
  }  // else it's an array.
}
INSTANTIATE_TEST_SUITE_P(String, ReverseTest,
                         testing::ValuesIn(GetFunctionTestsReverse()));

TEST(RepeatTest, OutputSizeTest) {
  absl::Status status;
  std::string output;
  absl::string_view simulate_large_text("a",
                                        std::numeric_limits<int64_t>::max());

  // large text and small rep_size
  EXPECT_FALSE(Repeat(simulate_large_text, 1, &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Output of REPEAT exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // small text and large rep_size
  EXPECT_FALSE(
      Repeat("a", std::numeric_limits<int64_t>::max(), &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Output of REPEAT exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // large text and large rep_size
  EXPECT_FALSE(Repeat(simulate_large_text, std::numeric_limits<int64_t>::max(),
                      &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Output of REPEAT exceeds max allowed output size of 1MB")));

  status = absl::OkStatus();

  // small text small rep_size but still exceeds output.
  int64_t rep_size = 1 << 18;
  EXPECT_FALSE(Repeat("¼¼¼a", rep_size, &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Output of REPEAT exceeds max allowed output size of 1MB")));
}

TEST(PaddingTest, OutputSizeTest) {
  absl::Status status;
  std::string output;
  int64_t large_pad_size = std::numeric_limits<int64_t>::max();

  // LeftPadBytes: large pads size.
  EXPECT_FALSE(LeftPadBytes("a", large_pad_size, "b", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // RightPadBytes: large pads size.
  EXPECT_FALSE(RightPadBytes("a", large_pad_size, "b", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // LeftPadUtf8:

  // large pad size and small text and small pattern
  EXPECT_FALSE(LeftPadUtf8("a", large_pad_size, "b", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  int64_t pad_size = (1 << 18) + 3;

  // small text and small pad_size but still output_size exceeds limit.
  EXPECT_FALSE(LeftPadUtf8("a", pad_size, "𠈓𠈓𠈓𠈓", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // RightPadUtf8:

  EXPECT_FALSE(RightPadUtf8("a", large_pad_size, "b", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
  status = absl::OkStatus();

  // small text and small pad_size but still output_size exceeds limit.
  EXPECT_FALSE(RightPadUtf8("a", pad_size, "𠈓𠈓𠈓𠈓", &output, &status));
  EXPECT_THAT(
      status,
      StatusIs(
          absl::StatusCode::kOutOfRange,
          HasSubstr(
              "Output of LPAD/RPAD exceeds max allowed output size of 1MB")));
}

typedef testing::TestWithParam<FunctionTestCall> CodePointsTemplateTest;
TEST_P(CodePointsTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  const Value arg = param.params.param(0);
  // Ignore tests with null input.
  if (arg.is_null()) return;
  if (function == "to_code_points") {
    if (arg.type()->IsBytes()) {
      TestArrayFunction<int64_t>(&BytesToCodePoints, param.params,
                                 arg.bytes_value());
    } else if (arg.type()->IsString()) {
      TestArrayFunction<int64_t>(&StringToCodePoints, param.params,
                                 arg.string_value());
    }
  } else {
    std::vector<int64_t> codepoints;
    for (const auto& element : arg.elements()) {
      codepoints.push_back(element.int64_value());
    }
    if (function == "code_points_to_bytes") {
      TestBytesFunction<std::string>(&CodePointsToBytes, param.params,
                                     codepoints);
    } else if (function == "code_points_to_string") {
      TestStringFunction<std::string>(&CodePointsToString, param.params,
                                      codepoints);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(String, CodePointsTemplateTest,
                         testing::ValuesIn(GetFunctionTestsCodePoints()));

TEST(LikeRewriteTest, GetRewriteForLikePattern) {
  struct TestCase {
    static TestCase NoRewriteBytes(absl::string_view pattern) {
      return TestCase{false, std::string(pattern), "",
                      LikeRewriteType::kNoRewrite};
    }
    static TestCase NoRewriteString(absl::string_view pattern) {
      return TestCase{true, std::string(pattern), "",
                      LikeRewriteType::kNoRewrite};
    }

    static TestCase StartsWithBytes(absl::string_view pattern,
                                    absl::string_view substring) {
      return TestCase{false, std::string(pattern), std::string(substring),
                      LikeRewriteType::kStartsWith};
    }
    static TestCase StartsWithString(absl::string_view pattern,
                                     absl::string_view substring) {
      return TestCase{true, std::string(pattern), std::string(substring),
                      LikeRewriteType::kStartsWith};
    }

    static TestCase EndsWithBytes(absl::string_view pattern,
                                  absl::string_view substring) {
      return TestCase{false, std::string(pattern), std::string(substring),
                      LikeRewriteType::kEndsWith};
    }
    static TestCase EndsWithString(absl::string_view pattern,
                                   absl::string_view substring) {
      return TestCase{true, std::string(pattern), std::string(substring),
                      LikeRewriteType::kEndsWith};
    }

    static TestCase ContainsBytes(absl::string_view pattern,
                                  absl::string_view substring) {
      return TestCase{false, std::string(pattern), std::string(substring),
                      LikeRewriteType::kContains};
    }
    static TestCase ContainsString(absl::string_view pattern,
                                   absl::string_view substring) {
      return TestCase{true, std::string(pattern), std::string(substring),
                      LikeRewriteType::kContains};
    }

    static TestCase EqualsBytes(absl::string_view pattern) {
      return TestCase{false, std::string(pattern), std::string(pattern),
                      LikeRewriteType::kEquals};
    }
    static TestCase EqualsString(absl::string_view pattern) {
      return TestCase{true, std::string(pattern), std::string(pattern),
                      LikeRewriteType::kEquals};
    }

    static TestCase NotNullBytes(absl::string_view pattern) {
      return TestCase{false, std::string(pattern), "",
                      LikeRewriteType::kNotNull};
    }
    static TestCase NotNullString(absl::string_view pattern) {
      return TestCase{true, std::string(pattern), "",
                      LikeRewriteType::kNotNull};
    }

    bool is_string;
    std::string pattern;
    std::string substring;
    LikeRewriteType expected_rewrite_type;
  };

  std::string all_bytes_but_special_characters;
  for (char c = std::numeric_limits<char>::min();
       c < std::numeric_limits<char>::max(); ++c) {
    switch (c) {
      case '_':
      case '\\':
      case '%':
        continue;
      default:
        break;
    }
    all_bytes_but_special_characters.push_back(c);
  }
  all_bytes_but_special_characters.push_back(std::numeric_limits<char>::max());

  const std::vector<TestCase> test_cases = {
      TestCase::NoRewriteBytes("f%oo"),
      TestCase::NoRewriteBytes("%f%oo"),
      TestCase::NoRewriteBytes("%fo%o%"),
      TestCase::NoRewriteBytes("f_oo"),
      TestCase::NoRewriteBytes("foo\\%"),
      TestCase::NoRewriteBytes("%fo%o%"),
      TestCase::NoRewriteString("f%oo"),
      TestCase::NoRewriteString("%f%oo"),
      TestCase::NoRewriteString("%fo%o%"),
      TestCase::NoRewriteString("f_oo"),
      TestCase::NoRewriteString("foo\\%"),
      TestCase::NoRewriteString("%fo%o%"),
      TestCase::NoRewriteString("foo_"),
      TestCase::NoRewriteString("_foo%"),
      TestCase::NoRewriteBytes("foo_"),
      TestCase::NoRewriteBytes("_foo%"),
      TestCase::NoRewriteString("foo_bar%"),
      TestCase::NoRewriteBytes("foo_bar%"),

      TestCase::EqualsBytes(""),
      TestCase::EqualsBytes("foo"),
      TestCase::EqualsString(""),

      TestCase::NotNullBytes("%"),
      TestCase::NotNullString("%"),
      TestCase::NotNullBytes("%%"),
      TestCase::NotNullString("%%"),
      TestCase::NotNullBytes("%%%%%"),
      TestCase::NotNullString("%%%%%"),

      TestCase::StartsWithString("foo%", "foo"),
      TestCase::StartsWithString("foo%%", "foo"),
      TestCase::EndsWithString("%foo", "foo"),
      TestCase::EndsWithString("%%foo", "foo"),
      TestCase::ContainsString("%foo%", "foo"),
      TestCase::ContainsString("%%%%foo%%", "foo"),
      TestCase::ContainsString("%foo%%%", "foo"),
      TestCase::StartsWithBytes("foo%", "foo"),
      TestCase::StartsWithBytes("foo%%", "foo"),
      TestCase::EndsWithBytes("%foo", "foo"),
      TestCase::EndsWithBytes("%%foo", "foo"),
      TestCase::ContainsBytes("%foo%", "foo"),
      TestCase::ContainsBytes("%%%%foo%%", "foo"),
      TestCase::ContainsBytes("%foo%%%", "foo"),

      // Multi-byte code points.
      TestCase::EqualsString("abcABCжщфЖЩФ"),
      TestCase::StartsWithString("abcABCжщфЖЩФ%%%", "abcABCжщфЖЩФ"),
      TestCase::EndsWithString("%%abcABCжщфЖЩФ", "abcABCжщфЖЩФ"),
      TestCase::ContainsString("%abcABCжщфЖЩФ%", "abcABCжщфЖЩФ"),
      // _ wildcard.
      TestCase::NoRewriteString("abcABC_жщфЖЩФ%"),
      TestCase::NoRewriteString("%abcABCжщф_ЖЩФ"),
      TestCase::NoRewriteString("%ab_cABCжщфЖЩФ%"),
      // % near the middle of the string.
      TestCase::NoRewriteString("abcABC%жщфЖЩФ%"),
      TestCase::NoRewriteString("%abcABCжщф%ЖЩФ"),
      TestCase::NoRewriteString("%ab%cABCжщфЖЩФ%"),

      // % with all possible bytes except \, _, and %.
      TestCase::ContainsBytes(
          absl::StrCat("%", all_bytes_but_special_characters, "%"),
          all_bytes_but_special_characters),
      TestCase::EndsWithBytes(
          absl::StrCat("%", all_bytes_but_special_characters),
          all_bytes_but_special_characters),
      TestCase::StartsWithBytes(
          absl::StrCat(all_bytes_but_special_characters, "%"),
          all_bytes_but_special_characters),
      TestCase::EqualsBytes(all_bytes_but_special_characters),
  };

  for (const auto& test_case : test_cases) {
    SCOPED_TRACE(absl::Substitute("is_string: $0, pattern: $1",
                                  test_case.is_string, test_case.pattern));
    absl::string_view substring;
    EXPECT_EQ(test_case.expected_rewrite_type,
              GetRewriteForLikePattern(test_case.is_string, test_case.pattern,
                                       &substring));
    EXPECT_EQ(test_case.substring, substring);
  }

  absl::string_view substring;
  EXPECT_EQ(LikeRewriteType::kEquals,
            GetRewriteForLikePattern(true /* is_string */, absl::string_view(),
                                     &substring));
  EXPECT_EQ(LikeRewriteType::kEquals,
            GetRewriteForLikePattern(false /* is_string */, absl::string_view(),
                                     &substring));
}

bool BytesToStringWrapper(absl::string_view str, absl::string_view format,
                          std::string* out, absl::Status* error) {
  *error = BytesToString(str, format, out);
  return error->ok();
}

bool StringToBytesWrapper(absl::string_view str, absl::string_view format,
                          std::string* out, absl::Status* error) {
  *error = StringToBytes(str, format, out);
  return error->ok();
}

typedef testing::TestWithParam<FunctionTestCall>
    BytesStringConversionTemplateTest;
TEST_P(BytesStringConversionTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  const std::string& function = param.function_name;
  if (param.params.param(0).is_null() || param.params.param(1).is_null()) {
    return;
  }
  if (function == "bytes_to_string") {
    TestStringFunction<std::string>(&BytesToStringWrapper, param.params,
                                    param.params.param(0).bytes_value(),
                                    param.params.param(1).string_value());
  } else if (function == "string_to_bytes") {
    TestBytesFunction<std::string>(&StringToBytesWrapper, param.params,
                                   param.params.param(0).string_value(),
                                   param.params.param(1).string_value());
  }
}

INSTANTIATE_TEST_SUITE_P(
    String, BytesStringConversionTemplateTest,
    testing::ValuesIn(GetFunctionTestsBytesStringConversion()));

typedef testing::TestWithParam<FunctionTestCall> SplitSubstrTemplateTest;
TEST_P(SplitSubstrTemplateTest, Testlib) {
  const FunctionTestCall& param = GetParam();
  int64_t num_params = param.params.num_params();

  for (int i = 0; i < num_params; ++i) {
    if (param.params.param(i).is_null()) {
      return;
    }
  }

  if (num_params == 3) {
    TestStringFunction<std::string>(&SplitSubstr, param.params,
                                    param.params.param(0).string_value(),
                                    param.params.param(1).string_value(),
                                    param.params.param(2).int64_value());
  } else {
    TestStringFunction<std::string>(&SplitSubstrWithCount, param.params,
                                    param.params.param(0).string_value(),
                                    param.params.param(1).string_value(),
                                    param.params.param(2).int64_value(),
                                    param.params.param(3).int64_value());
  }
}

INSTANTIATE_TEST_SUITE_P(
    String, SplitSubstrTemplateTest,
    testing::ValuesIn(GetFunctionTestsSplitSubstr(/*skip_collation=*/true)));

// Substring search must take linear time. With a quadratic-time search, each of
// these calls takes seconds to minutes, and the test times out.
constexpr int64_t kLargeSize = 2 << 20;

TEST(SubstringSearchTest, AdversarialInputsAreLinearTime) {
  const std::string str(kLargeSize, 'a');
  // Every position in `str` is a candidate match that fails at the last byte.
  const std::string no_match =
      absl::StrCat(std::string(kLargeSize / 2 - 1, 'a'), "b");
  absl::Status error;

  int64_t pos;
  ASSERT_TRUE(StrposUtf8(str, no_match, &pos, &error));
  EXPECT_EQ(pos, 0);
  ASSERT_TRUE(StrposBytes(str, no_match, &pos, &error));
  EXPECT_EQ(pos, 0);
  ASSERT_TRUE(StrPosOccurrenceUtf8(str, no_match, -1, 1, &pos, &error));
  EXPECT_EQ(pos, 0);
  ASSERT_TRUE(StrPosOccurrenceBytes(str, no_match, -1, 1, &pos, &error));
  EXPECT_EQ(pos, 0);

  std::string replaced;
  EXPECT_FALSE(ReplaceUtf8(str, no_match, "", &replaced, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange,
                              HasSubstr("exceeds max allowed output size")));

  std::vector<absl::string_view> pieces;
  ASSERT_TRUE(SplitUtf8(str, no_match, &pieces, &error));
  EXPECT_THAT(pieces, ::testing::ElementsAre(str));
  ASSERT_TRUE(SplitBytes(str, no_match, &pieces, &error));
  EXPECT_THAT(pieces, ::testing::ElementsAre(str));

  std::string split_substr;
  GOOGLESQL_ASSERT_OK(SplitSubstr(str, no_match, 1, &split_substr));
  EXPECT_EQ(split_substr, str);
}

TEST(SubstringSearchTest, ManyOverlappingOccurrencesAreLinearTime) {
  const std::string str(kLargeSize, 'a');
  const std::string substr(kLargeSize / 2, 'a');
  // There are kLargeSize / 2 + 1 overlapping occurrences.
  const int64_t num_occurrences = kLargeSize / 2 + 1;
  absl::Status error;
  int64_t pos;
  ASSERT_TRUE(
      StrPosOccurrenceUtf8(str, substr, 1, num_occurrences, &pos, &error));
  EXPECT_EQ(pos, num_occurrences);
  ASSERT_TRUE(
      StrPosOccurrenceUtf8(str, substr, 1, num_occurrences + 1, &pos, &error));
  EXPECT_EQ(pos, 0);
  ASSERT_TRUE(
      StrPosOccurrenceBytes(str, substr, 1, num_occurrences, &pos, &error));
  EXPECT_EQ(pos, num_occurrences);
  ASSERT_TRUE(
      StrPosOccurrenceUtf8(str, substr, -1, num_occurrences, &pos, &error));
  EXPECT_EQ(pos, 1);
  ASSERT_TRUE(
      StrPosOccurrenceBytes(str, substr, -1, num_occurrences, &pos, &error));
  EXPECT_EQ(pos, 1);
  ASSERT_TRUE(StrPosOccurrenceBytes(str, substr, -1, num_occurrences + 1, &pos,
                                    &error));
  EXPECT_EQ(pos, 0);
}

// A needle longer than the haystack returns 0 without building search state,
// but argument and UTF-8 errors are still reported.
TEST(SubstringSearchTest, NeedleLongerThanHaystack) {
  const std::string needle(100, 'a');
  absl::Status error;
  int64_t pos = -1;
  for (int64_t p : {1, 2, 100, -1, -2, -100}) {
    SCOPED_TRACE(p);
    ASSERT_TRUE(StrPosOccurrenceUtf8("aaa", needle, p, 1, &pos, &error));
    EXPECT_EQ(pos, 0);
    ASSERT_TRUE(StrPosOccurrenceBytes("aaa", needle, p, 1, &pos, &error));
    EXPECT_EQ(pos, 0);
    ASSERT_TRUE(StrPosOccurrenceUtf8WithSearcher(
        "aaa", SubstringSearcher(needle), p, 1, &pos, &error));
    EXPECT_EQ(pos, 0);
    ASSERT_TRUE(StrPosOccurrenceBytesWithSearcher(
        "aaa", SubstringSearcher(needle), p, 1, &pos, &error));
    EXPECT_EQ(pos, 0);
  }
  EXPECT_FALSE(StrPosOccurrenceUtf8("aaa", needle, 0, 1, &pos, &error));
  EXPECT_FALSE(StrPosOccurrenceBytes("aaa", needle, 1, 0, &pos, &error));
  // The invalid UTF-8 byte is skipped by `pos` before searching.
  EXPECT_FALSE(StrPosOccurrenceUtf8("\xFF!", needle, 2, 1, &pos, &error));
  EXPECT_FALSE(StrPosOccurrenceUtf8("!\xFF", needle, -2, 1, &pos, &error));
}

// Tests with explicit expected values for the substring search functions. Each
// expectation is checked for the string version and for the `*WithSearcher`
// version, with a searcher built by `SubstringSearcher(needle)` (which always
// precomputes the Two-Way parameters for needles longer than
// kMaxShortNeedleSize) and with a searcher limited to the haystack size (as
// the string versions build, which skips the precomputation when naive search
// is linear).
//
// Most cases use needles longer than kMaxShortNeedleSize, containing multibyte
// UTF-8 characters, in haystacks long enough that both kinds of searchers use
// the Two-Way algorithm (see SubstringSearchExpectedValuesTest.UsesTwoWay).

constexpr absl::string_view kTwoByteChar = "\xC3\xA9";  // "é"

std::string Repeat(absl::string_view s, int n) {
  std::string out;
  for (int i = 0; i < n; ++i) absl::StrAppend(&out, s);
  return out;
}

// A non-periodic needle of 81 bytes and 41 characters: 40 "é", then "b".
std::string LongNeedle() { return absl::StrCat(Repeat(kTwoByteChar, 40), "b"); }

// A long needle that does not occur in LongNeedleHaystack().
std::string AbsentLongNeedle() {
  return absl::StrCat(Repeat(kTwoByteChar, 40), "c");
}

// 1000 "é".
std::string Filler() { return Repeat(kTwoByteChar, 1000); }

// 2083 characters (4163 bytes), with LongNeedle() at characters 1001 and 2042
// (bytes 2001 and 4082). Every "é" starts a partial match of 40 characters.
std::string LongNeedleHaystack() {
  return absl::StrCat(Filler(), LongNeedle(), Filler(), LongNeedle(), "x");
}

// A needle of 90 bytes and 60 characters: "éa" repeated 30 times. Its smallest
// period is 3 bytes (2 characters).
std::string PeriodicNeedle() {
  return Repeat(absl::StrCat(kTwoByteChar, "a"), 30);
}

// 2064 characters (4096 bytes): 1000 "é", then "éa" repeated 32 times, then
// 1000 "é". PeriodicNeedle() occurs (overlapping) at characters 1001, 1003, and
// 1005 (bytes 2001, 2004, and 2007).
std::string PeriodicNeedleHaystack() {
  return absl::StrCat(Filler(), Repeat(absl::StrCat(kTwoByteChar, "a"), 32),
                      Filler());
}

// Returns searchers for `needle` as described above.
std::vector<SubstringSearcher> SearchersFor(absl::string_view needle,
                                            absl::string_view haystack) {
  return {SubstringSearcher(needle),
          SubstringSearcher(needle, haystack.size())};
}

using StrPosOccurrenceFn = bool (*)(absl::string_view, absl::string_view,
                                    int64_t, int64_t, int64_t*, absl::Status*);
using StrPosOccurrenceWithSearcherFn = bool (*)(absl::string_view,
                                                const SubstringSearcher&,
                                                int64_t, int64_t, int64_t*,
                                                absl::Status*);
using StrposFn = bool (*)(absl::string_view, absl::string_view, int64_t*,
                          absl::Status*);
using StrposWithSearcherFn = bool (*)(absl::string_view,
                                      const SubstringSearcher&, int64_t*,
                                      absl::Status*);

void ExpectInstr(StrPosOccurrenceFn instr,
                 StrPosOccurrenceWithSearcherFn instr_with_searcher,
                 StrposFn strpos, StrposWithSearcherFn strpos_with_searcher,
                 absl::string_view haystack, absl::string_view needle,
                 int64_t pos, int64_t occurrence, int64_t expected) {
  SCOPED_TRACE(
      absl::Substitute("haystack size $0, needle size $1, pos $2, "
                       "occurrence $3",
                       haystack.size(), needle.size(), pos, occurrence));
  absl::Status error;
  int64_t out = -1;
  ASSERT_TRUE(instr(haystack, needle, pos, occurrence, &out, &error));
  EXPECT_EQ(out, expected);
  for (const SubstringSearcher& searcher : SearchersFor(needle, haystack)) {
    out = -1;
    ASSERT_TRUE(
        instr_with_searcher(haystack, searcher, pos, occurrence, &out, &error));
    EXPECT_EQ(out, expected);
  }
  if (pos == 1 && occurrence == 1) {
    out = -1;
    ASSERT_TRUE(strpos(haystack, needle, &out, &error));
    EXPECT_EQ(out, expected);
    for (const SubstringSearcher& searcher : SearchersFor(needle, haystack)) {
      out = -1;
      ASSERT_TRUE(strpos_with_searcher(haystack, searcher, &out, &error));
      EXPECT_EQ(out, expected);
    }
  }
}

// Expects INSTR(haystack, needle, pos, occurrence) on STRING to be `expected`.
// If `pos` and `occurrence` are 1, also checks STRPOS.
void ExpectInstrUtf8(absl::string_view haystack, absl::string_view needle,
                     int64_t pos, int64_t occurrence, int64_t expected) {
  ExpectInstr(&StrPosOccurrenceUtf8, &StrPosOccurrenceUtf8WithSearcher,
              &StrposUtf8, &StrposUtf8WithSearcher, haystack, needle, pos,
              occurrence, expected);
}

// Same as ExpectInstrUtf8, for BYTES.
void ExpectInstrBytes(absl::string_view haystack, absl::string_view needle,
                      int64_t pos, int64_t occurrence, int64_t expected) {
  ExpectInstr(&StrPosOccurrenceBytes, &StrPosOccurrenceBytesWithSearcher,
              &StrposBytes, &StrposBytesWithSearcher, haystack, needle, pos,
              occurrence, expected);
}

// Expects REPLACE(haystack, oldsub, newsub) to be `expected`, for STRING and
// BYTES.
void ExpectReplace(absl::string_view haystack, absl::string_view oldsub,
                   absl::string_view newsub, absl::string_view expected) {
  SCOPED_TRACE(absl::Substitute("haystack size $0, oldsub size $1",
                                haystack.size(), oldsub.size()));
  absl::Status error;
  std::string out;
  ASSERT_TRUE(ReplaceUtf8(haystack, oldsub, newsub, &out, &error));
  EXPECT_EQ(out, expected);
  ASSERT_TRUE(ReplaceBytes(haystack, oldsub, newsub, &out, &error));
  EXPECT_EQ(out, expected);
  for (const SubstringSearcher& searcher : SearchersFor(oldsub, haystack)) {
    ASSERT_TRUE(
        ReplaceUtf8WithSearcher(haystack, searcher, newsub, &out, &error));
    EXPECT_EQ(out, expected);
    ASSERT_TRUE(
        ReplaceBytesWithSearcher(haystack, searcher, newsub, &out, &error));
    EXPECT_EQ(out, expected);
  }
}

// Expects SPLIT(haystack, delimiter) to be `expected_utf8` for STRING and
// `expected_bytes` for BYTES. (They differ only for an empty delimiter, which
// splits STRING into characters and BYTES into bytes.)
void ExpectSplit(absl::string_view haystack, absl::string_view delimiter,
                 const std::vector<std::string>& expected_utf8,
                 const std::vector<std::string>& expected_bytes) {
  SCOPED_TRACE(absl::Substitute("haystack size $0, delimiter size $1",
                                haystack.size(), delimiter.size()));
  absl::Status error;
  std::vector<std::string> pieces;
  std::vector<absl::string_view> views;
  ASSERT_TRUE(SplitUtf8(haystack, delimiter, &pieces, &error));
  EXPECT_EQ(pieces, expected_utf8);
  ASSERT_TRUE(SplitUtf8(haystack, delimiter, &views, &error));
  EXPECT_THAT(views, ::testing::ElementsAreArray(expected_utf8));
  ASSERT_TRUE(SplitBytes(haystack, delimiter, &pieces, &error));
  EXPECT_EQ(pieces, expected_bytes);
  ASSERT_TRUE(SplitBytes(haystack, delimiter, &views, &error));
  EXPECT_THAT(views, ::testing::ElementsAreArray(expected_bytes));
  for (const SubstringSearcher& searcher : SearchersFor(delimiter, haystack)) {
    ASSERT_TRUE(SplitUtf8WithSearcher(haystack, searcher, &pieces, &error));
    EXPECT_EQ(pieces, expected_utf8);
    ASSERT_TRUE(SplitUtf8WithSearcher(haystack, searcher, &views, &error));
    EXPECT_THAT(views, ::testing::ElementsAreArray(expected_utf8));
    ASSERT_TRUE(SplitBytesWithSearcher(haystack, searcher, &pieces, &error));
    EXPECT_EQ(pieces, expected_bytes);
    ASSERT_TRUE(SplitBytesWithSearcher(haystack, searcher, &views, &error));
    EXPECT_THAT(views, ::testing::ElementsAreArray(expected_bytes));
  }
}

// Expects SPLIT(haystack, delimiter) to be `expected`, for STRING and BYTES.
void ExpectSplit(absl::string_view haystack, absl::string_view delimiter,
                 const std::vector<std::string>& expected) {
  ExpectSplit(haystack, delimiter, expected, expected);
}

// Expects SPLIT_SUBSTR(text, delimiter, start_index) to be `expected`.
void ExpectSplitSubstr(absl::string_view text, absl::string_view delimiter,
                       int64_t start_index, absl::string_view expected) {
  SCOPED_TRACE(absl::Substitute("text size $0, delimiter size $1, start $2",
                                text.size(), delimiter.size(), start_index));
  std::string out;
  GOOGLESQL_ASSERT_OK(SplitSubstr(text, delimiter, start_index, &out));
  EXPECT_EQ(out, expected);
  for (const SubstringSearcher& searcher : SearchersFor(delimiter, text)) {
    GOOGLESQL_ASSERT_OK(SplitSubstrWithSearcher(text, searcher, start_index, &out));
    EXPECT_EQ(out, expected);
  }
}

// Expects SPLIT_SUBSTR(text, delimiter, start_index, count) to be `expected`.
void ExpectSplitSubstrWithCount(absl::string_view text,
                                absl::string_view delimiter,
                                int64_t start_index, int64_t count,
                                absl::string_view expected) {
  SCOPED_TRACE(
      absl::Substitute("text size $0, delimiter size $1, start $2, count $3",
                       text.size(), delimiter.size(), start_index, count));
  std::string out;
  GOOGLESQL_ASSERT_OK(SplitSubstrWithCount(text, delimiter, start_index, count, &out));
  EXPECT_EQ(out, expected);
  for (const SubstringSearcher& searcher : SearchersFor(delimiter, text)) {
    GOOGLESQL_ASSERT_OK(SplitSubstrWithCountWithSearcher(text, searcher, start_index,
                                               count, &out));
    EXPECT_EQ(out, expected);
  }
}

// Expects SPLIT_SUBSTR(text, delimiter, start_index[, 1]) to fail with an
// error containing `message`.
void ExpectSplitSubstrError(absl::string_view text, absl::string_view delimiter,
                            int64_t start_index, absl::string_view message) {
  SCOPED_TRACE(absl::Substitute("text size $0, delimiter size $1, start $2",
                                text.size(), delimiter.size(), start_index));
  const auto matcher =
      StatusIs(absl::StatusCode::kOutOfRange, HasSubstr(message));
  std::string out;
  EXPECT_THAT(SplitSubstr(text, delimiter, start_index, &out), matcher);
  EXPECT_THAT(SplitSubstrWithCount(text, delimiter, start_index, 1, &out),
              matcher);
  for (const SubstringSearcher& searcher : SearchersFor(delimiter, text)) {
    EXPECT_THAT(SplitSubstrWithSearcher(text, searcher, start_index, &out),
                matcher);
    EXPECT_THAT(
        SplitSubstrWithCountWithSearcher(text, searcher, start_index, 1, &out),
        matcher);
  }
}

// The long-needle test inputs must be large enough that the string versions
// use the Two-Way algorithm rather than absl::string_view::find().
TEST(SubstringSearchExpectedValuesTest, UsesTwoWay) {
  EXPECT_GT(LongNeedle().size(), kMaxShortNeedleSize);
  EXPECT_GT(PeriodicNeedle().size(), kMaxShortNeedleSize);
  EXPECT_FALSE(
      NaiveSearchIsLinear(LongNeedle().size(), LongNeedleHaystack().size()));
  EXPECT_FALSE(NaiveSearchIsLinear(PeriodicNeedle().size(),
                                   PeriodicNeedleHaystack().size()));
  EXPECT_EQ(SubstringSearcher(PeriodicNeedle()).short_period(), 3u);
}

TEST(SubstringSearchExpectedValuesTest, InstrShortNeedle) {
  ExpectInstrUtf8("abcab,ab,,", "ab", 1, 1, 1);
  ExpectInstrUtf8("abcab,ab,,", "ab", 1, 2, 4);
  ExpectInstrUtf8("abcab,ab,,", "ab", 1, 3, 7);
  ExpectInstrUtf8("abcab,ab,,", "ab", 1, 4, 0);
  ExpectInstrUtf8("abcab,ab,,", "ab", 2, 1, 4);
  ExpectInstrUtf8("abcab,ab,,", "ab", -1, 1, 7);
  ExpectInstrUtf8("abcab,ab,,", "ab", -1, 3, 1);
  ExpectInstrUtf8("abcab,ab,,", "ab", -5, 1, 4);
  ExpectInstrUtf8("abcab,ab,,", "x", 1, 1, 0);
  ExpectInstrUtf8("abcab,ab,,", "x", -1, 1, 0);
  ExpectInstrUtf8("ab", "", 1, 1, 1);
  ExpectInstrUtf8("ab", "", 1, 3, 3);
  ExpectInstrUtf8("ab", "", 1, 4, 0);
  ExpectInstrUtf8("ab", "", -1, 1, 3);

  // "été"
  const std::string ete = absl::StrCat(kTwoByteChar, "t", kTwoByteChar);
  ExpectInstrUtf8(ete, kTwoByteChar, 1, 1, 1);
  ExpectInstrUtf8(ete, kTwoByteChar, 1, 2, 3);
  ExpectInstrUtf8(ete, kTwoByteChar, -1, 1, 3);
  ExpectInstrUtf8(ete, kTwoByteChar, -2, 1, 1);
  ExpectInstrBytes(ete, kTwoByteChar, 1, 1, 1);
  ExpectInstrBytes(ete, kTwoByteChar, 1, 2, 4);
  ExpectInstrBytes(ete, kTwoByteChar, -1, 1, 4);
  ExpectInstrBytes(ete, kTwoByteChar, -2, 1, 4);
  ExpectInstrBytes(ete, kTwoByteChar, -3, 1, 1);
}

TEST(SubstringSearchExpectedValuesTest, InstrLongNeedleUtf8) {
  const std::string haystack = LongNeedleHaystack();
  const std::string needle = LongNeedle();
  ExpectInstrUtf8(haystack, needle, 1, 1, 1001);
  ExpectInstrUtf8(haystack, needle, 1, 2, 2042);
  ExpectInstrUtf8(haystack, needle, 1, 3, 0);
  ExpectInstrUtf8(haystack, needle, 1001, 1, 1001);
  ExpectInstrUtf8(haystack, needle, 1002, 1, 2042);
  ExpectInstrUtf8(haystack, needle, 2043, 1, 0);
  // Negative positions. Position -k starts the backward search at character
  // 2084 - k.
  ExpectInstrUtf8(haystack, needle, -1, 1, 2042);
  ExpectInstrUtf8(haystack, needle, -1, 2, 1001);
  ExpectInstrUtf8(haystack, needle, -1, 3, 0);
  ExpectInstrUtf8(haystack, needle, -42, 1, 2042);
  ExpectInstrUtf8(haystack, needle, -43, 1, 1001);
  ExpectInstrUtf8(haystack, needle, -1083, 1, 1001);
  ExpectInstrUtf8(haystack, needle, -1084, 1, 0);

  ExpectInstrUtf8(haystack, AbsentLongNeedle(), 1, 1, 0);
  ExpectInstrUtf8(haystack, AbsentLongNeedle(), -1, 1, 0);
}

TEST(SubstringSearchExpectedValuesTest, InstrLongNeedleBytes) {
  const std::string haystack = LongNeedleHaystack();
  const std::string needle = LongNeedle();
  ExpectInstrBytes(haystack, needle, 1, 1, 2001);
  ExpectInstrBytes(haystack, needle, 1, 2, 4082);
  ExpectInstrBytes(haystack, needle, 1, 3, 0);
  ExpectInstrBytes(haystack, needle, 2001, 1, 2001);
  // Starts in the middle of the first character of the first occurrence.
  ExpectInstrBytes(haystack, needle, 2002, 1, 4082);
  ExpectInstrBytes(haystack, needle, 4083, 1, 0);
  // Negative positions. Position -k starts the backward search at byte
  // 4164 - k.
  ExpectInstrBytes(haystack, needle, -1, 1, 4082);
  ExpectInstrBytes(haystack, needle, -1, 2, 2001);
  ExpectInstrBytes(haystack, needle, -1, 3, 0);
  ExpectInstrBytes(haystack, needle, -82, 1, 4082);
  ExpectInstrBytes(haystack, needle, -83, 1, 2001);
  ExpectInstrBytes(haystack, needle, -2163, 1, 2001);
  ExpectInstrBytes(haystack, needle, -2164, 1, 0);

  ExpectInstrBytes(haystack, AbsentLongNeedle(), 1, 1, 0);
  ExpectInstrBytes(haystack, AbsentLongNeedle(), -1, 1, 0);
}

TEST(SubstringSearchExpectedValuesTest, InstrPeriodicLongNeedleUtf8) {
  const std::string haystack = PeriodicNeedleHaystack();
  const std::string needle = PeriodicNeedle();
  ExpectInstrUtf8(haystack, needle, 1, 1, 1001);
  ExpectInstrUtf8(haystack, needle, 1, 2, 1003);
  ExpectInstrUtf8(haystack, needle, 1, 3, 1005);
  ExpectInstrUtf8(haystack, needle, 1, 4, 0);
  ExpectInstrUtf8(haystack, needle, 1002, 1, 1003);
  ExpectInstrUtf8(haystack, needle, 1004, 1, 1005);
  ExpectInstrUtf8(haystack, needle, 1004, 2, 0);
  // Negative positions. Position -k starts the backward search at character
  // 2065 - k.
  ExpectInstrUtf8(haystack, needle, -1, 1, 1005);
  ExpectInstrUtf8(haystack, needle, -1, 2, 1003);
  ExpectInstrUtf8(haystack, needle, -1, 3, 1001);
  ExpectInstrUtf8(haystack, needle, -1, 4, 0);
  ExpectInstrUtf8(haystack, needle, -1060, 1, 1005);
  ExpectInstrUtf8(haystack, needle, -1061, 1, 1003);
  ExpectInstrUtf8(haystack, needle, -1061, 2, 1001);
  ExpectInstrUtf8(haystack, needle, -1061, 3, 0);
}

TEST(SubstringSearchExpectedValuesTest, InstrPeriodicLongNeedleBytes) {
  const std::string haystack = PeriodicNeedleHaystack();
  const std::string needle = PeriodicNeedle();
  ExpectInstrBytes(haystack, needle, 1, 1, 2001);
  ExpectInstrBytes(haystack, needle, 1, 2, 2004);
  ExpectInstrBytes(haystack, needle, 1, 3, 2007);
  ExpectInstrBytes(haystack, needle, 1, 4, 0);
  ExpectInstrBytes(haystack, needle, 2002, 1, 2004);
  // Negative positions. Position -k starts the backward search at byte
  // 4097 - k.
  ExpectInstrBytes(haystack, needle, -1, 1, 2007);
  ExpectInstrBytes(haystack, needle, -1, 2, 2004);
  ExpectInstrBytes(haystack, needle, -1, 3, 2001);
  ExpectInstrBytes(haystack, needle, -1, 4, 0);
  ExpectInstrBytes(haystack, needle, -2090, 1, 2007);
  ExpectInstrBytes(haystack, needle, -2091, 1, 2004);
  ExpectInstrBytes(haystack, needle, -2091, 2, 2001);
}

TEST(SubstringSearchExpectedValuesTest, Replace) {
  ExpectReplace("abcab,ab,,", "ab", "xy", "xycxy,xy,,");
  ExpectReplace("abcab,ab,,", "ab", "", "c,,,");
  ExpectReplace(absl::StrCat(kTwoByteChar, "t", kTwoByteChar), kTwoByteChar,
                "e", "ete");

  ExpectReplace(LongNeedleHaystack(), LongNeedle(), "Z",
                absl::StrCat(Filler(), "Z", Filler(), "Zx"));
  ExpectReplace(LongNeedleHaystack(), AbsentLongNeedle(), "Z",
                LongNeedleHaystack());
  // Occurrences don't overlap, so only the first one is replaced, leaving two
  // "éa" of the 32.
  ExpectReplace(PeriodicNeedleHaystack(), PeriodicNeedle(), "Z",
                absl::StrCat(Filler(), "Z", kTwoByteChar, "a", kTwoByteChar,
                             "a", Filler()));
}

TEST(SubstringSearchExpectedValuesTest, Split) {
  ExpectSplit("abcab,ab,,", ",", {"abcab", "ab", "", ""});
  ExpectSplit("abcab,ab,,", "ab", {"", "c", ",", ",,"});

  ExpectSplit(LongNeedleHaystack(), LongNeedle(), {Filler(), Filler(), "x"});
  ExpectSplit(LongNeedleHaystack(), AbsentLongNeedle(), {LongNeedleHaystack()});
  ExpectSplit(LongNeedle(), LongNeedle(), {"", ""});
  ExpectSplit(
      PeriodicNeedleHaystack(), PeriodicNeedle(),
      {Filler(), absl::StrCat(kTwoByteChar, "a", kTwoByteChar, "a", Filler())});
}

TEST(SubstringSearchExpectedValuesTest, SplitSubstr) {
  ExpectSplitSubstr("a,b,c", ",", 2, "b,c");
  ExpectSplitSubstr("a,b,c", ",", -1, "c");
  ExpectSplitSubstrWithCount("a,b,c", ",", 2, 1, "b");

  const std::string haystack = LongNeedleHaystack();
  const std::string needle = LongNeedle();
  ExpectSplitSubstr(haystack, needle, 1, haystack);
  ExpectSplitSubstr(haystack, needle, 2, absl::StrCat(Filler(), needle, "x"));
  ExpectSplitSubstr(haystack, needle, 3, "x");
  ExpectSplitSubstr(haystack, needle, 4, "");
  ExpectSplitSubstr(haystack, needle, -1, "x");
  ExpectSplitSubstr(haystack, needle, -2, absl::StrCat(Filler(), needle, "x"));
  ExpectSplitSubstr(haystack, needle, -5, haystack);
  ExpectSplitSubstrWithCount(haystack, needle, 1, 2,
                             absl::StrCat(Filler(), needle, Filler()));
  ExpectSplitSubstrWithCount(haystack, needle, 2, 1, Filler());
  ExpectSplitSubstrWithCount(haystack, needle, -1, 5, "x");

  ExpectSplitSubstrWithCount(PeriodicNeedleHaystack(), PeriodicNeedle(), 1, 1,
                             Filler());
  ExpectSplitSubstr(
      PeriodicNeedleHaystack(), PeriodicNeedle(), 2,
      absl::StrCat(kTwoByteChar, "a", kTwoByteChar, "a", Filler()));
}

// Empty and one-character haystacks, empty needles, needles longer than the
// haystack, and positions outside the haystack.
TEST(SubstringSearchExpectedValuesTest, EdgeCases) {
  const std::string long_needle = LongNeedle();
  for (const auto& expect_instr : {&ExpectInstrUtf8, &ExpectInstrBytes}) {
    expect_instr("", "a", 1, 1, 0);
    expect_instr("", "a", -1, 1, 0);
    expect_instr("", "", 1, 1, 1);
    expect_instr("", "", 1, 2, 0);
    expect_instr("a", "a", 1, 1, 1);
    expect_instr("a", "a", 1, 2, 0);
    expect_instr("a", "a", 2, 1, 0);
    expect_instr("a", "a", -1, 1, 1);
    expect_instr("a", "a", -2, 1, 0);
    expect_instr("abc", "c", 5, 1, 0);
    expect_instr("abc", "", 4, 1, 4);
    expect_instr("abc", "", 5, 1, 0);
    expect_instr("abc", "a", -3, 1, 1);
    expect_instr("abc", "a", -4, 1, 0);
    expect_instr("aaa", long_needle, 1, 1, 0);
    expect_instr("aaa", long_needle, -1, 1, 0);
  }

  // An empty `oldsub` leaves the string unchanged.
  ExpectReplace("abc", "", "xy", "abc");
  ExpectReplace("", "", "xy", "");
  ExpectReplace("", "a", "xy", "");
  ExpectReplace("a", "a", "", "");
  ExpectReplace("a", "a", "xy", "xy");
  ExpectReplace("aaa", long_needle, "Z", "aaa");

  ExpectSplit("", "a", {""});
  ExpectSplit("", "", {""});
  ExpectSplit("a", "a", {"", ""});
  ExpectSplit("a", ",", {"a"});
  ExpectSplit("aaa", long_needle, {"aaa"});
  // An empty delimiter splits STRING into characters, and BYTES into bytes.
  ExpectSplit("ab", "", {"a", "b"});
  ExpectSplit(absl::StrCat(kTwoByteChar, "t", kTwoByteChar), "",
              {std::string(kTwoByteChar), "t", std::string(kTwoByteChar)},
              {"\xC3", "\xA9", "t", "\xC3", "\xA9"});

  ExpectSplitSubstr("", ",", 1, "");
  ExpectSplitSubstr("", ",", -1, "");
  ExpectSplitSubstr("a", ",", 1, "a");
  ExpectSplitSubstr("a", "a", 1, "a");
  ExpectSplitSubstr("a", "a", 2, "");
  ExpectSplitSubstr("aaa", long_needle, 1, "aaa");
  ExpectSplitSubstr("aaa", long_needle, 2, "");
  ExpectSplitSubstrError(
      "abc", "", 1, "Delimiter of SPLIT_SUBSTR function must be non-empty");
  ExpectSplitSubstrError(
      "", "", 1, "Delimiter of SPLIT_SUBSTR function must be non-empty");
}

// A single searcher can be reused for different haystacks and functions.
TEST(SubstringSearchExpectedValuesTest, SearcherIsReusable) {
  const std::string needle = LongNeedle();
  const SubstringSearcher searcher(needle);
  const std::string long_haystack = LongNeedleHaystack();
  const std::string short_haystack = absl::StrCat("x", needle, "y");
  absl::Status error;
  int64_t pos;
  ASSERT_TRUE(StrposUtf8WithSearcher(long_haystack, searcher, &pos, &error));
  EXPECT_EQ(pos, 1001);
  ASSERT_TRUE(StrposUtf8WithSearcher(short_haystack, searcher, &pos, &error));
  EXPECT_EQ(pos, 2);
  ASSERT_TRUE(StrPosOccurrenceBytesWithSearcher(long_haystack, searcher, -1, 1,
                                                &pos, &error));
  EXPECT_EQ(pos, 4082);
  std::string replaced;
  ASSERT_TRUE(ReplaceUtf8WithSearcher(short_haystack, searcher, "Z", &replaced,
                                      &error));
  EXPECT_EQ(replaced, "xZy");
  std::vector<absl::string_view> pieces;
  ASSERT_TRUE(SplitBytesWithSearcher(long_haystack, searcher, &pieces, &error));
  EXPECT_THAT(pieces, ::testing::ElementsAre(Filler(), Filler(), "x"));
  std::string split_substr;
  GOOGLESQL_ASSERT_OK(
      SplitSubstrWithSearcher(short_haystack, searcher, 2, &split_substr));
  EXPECT_EQ(split_substr, "y");
}

TEST(SplitMaxElementsTest, ExactBoundaryAndExceeded) {
  auto expect_ok_and_fail = [](absl::string_view input,
                               absl::string_view delimiter,
                               const std::vector<std::string>& expected_utf8,
                               const std::vector<std::string>& expected_bytes) {
    SCOPED_TRACE(
        absl::Substitute("input='$0' delimiter='$1'", input, delimiter));
    const int64_t exact_utf8 = static_cast<int64_t>(expected_utf8.size());
    const int64_t exact_bytes = static_cast<int64_t>(expected_bytes.size());

    // Exact boundary succeeds and exact - 1 fails with RESOURCE_EXHAUSTED for
    // string/string_view and direct/WithSearcher overloads.
    auto check_split = [](auto split_fn, auto& out, int64_t exact,
                          const std::vector<std::string>& expected) {
      absl::Status error;
      out = {"stale"};
      EXPECT_TRUE(split_fn(exact, &out, &error));
      GOOGLESQL_EXPECT_OK(error);
      EXPECT_THAT(out, ElementsAreArray(expected));

      error = absl::OkStatus();
      out = {"stale"};
      EXPECT_FALSE(split_fn(exact - 1, &out, &error));
      EXPECT_THAT(error, StatusIs(absl::StatusCode::kResourceExhausted,
                                  HasSubstr("exceeds the maximum allowed")));
      EXPECT_THAT(out, IsEmpty());
    };

    const SubstringSearcher searcher(delimiter);
    std::vector<std::string> str_out;
    std::vector<absl::string_view> view_out;
    auto check_utf8 = [&](auto& out) {
      check_split(
          [&](int64_t max_elements, auto* dst, absl::Status* err) {
            return SplitUtf8(input, delimiter, max_elements, dst, err);
          },
          out, exact_utf8, expected_utf8);
      check_split(
          [&](int64_t max_elements, auto* dst, absl::Status* err) {
            return SplitUtf8WithSearcher(input, searcher, max_elements, dst,
                                         err);
          },
          out, exact_utf8, expected_utf8);
    };
    auto check_bytes = [&](auto& out) {
      check_split(
          [&](int64_t max_elements, auto* dst, absl::Status* err) {
            return SplitBytes(input, delimiter, max_elements, dst, err);
          },
          out, exact_bytes, expected_bytes);
      check_split(
          [&](int64_t max_elements, auto* dst, absl::Status* err) {
            return SplitBytesWithSearcher(input, searcher, max_elements, dst,
                                          err);
          },
          out, exact_bytes, expected_bytes);
    };
    check_utf8(str_out);
    check_utf8(view_out);
    check_bytes(str_out);
    check_bytes(view_out);
  };

  expect_ok_and_fail("", ",", {""}, {""});
  expect_ok_and_fail(absl::string_view(), ",", {""}, {""});
  expect_ok_and_fail("", "", {""}, {""});
  expect_ok_and_fail("a", ",", {"a"}, {"a"});
  expect_ok_and_fail("a,b,c", ",", {"a", "b", "c"}, {"a", "b", "c"});
  expect_ok_and_fail("a,", ",", {"a", ""}, {"a", ""});
  expect_ok_and_fail(",,,", ",", {"", "", "", ""}, {"", "", "", ""});
  expect_ok_and_fail("abcd", "", {"a", "b", "c", "d"}, {"a", "b", "c", "d"});
  expect_ok_and_fail(absl::StrCat(kTwoByteChar, "x"), "",
                     {std::string(kTwoByteChar), "x"}, {"\xC3", "\xA9", "x"});
  // 4-byte UTF-8 characters (str.size() % 4 == 0) exercise the exact min_chars
  // boundary for empty delimiters.
  expect_ok_and_fail("\xF0\x9F\x98\x80", "", {"\xF0\x9F\x98\x80"},
                     {"\xF0", "\x9F", "\x98", "\x80"});
  expect_ok_and_fail(
      "\xF0\x9F\x98\x80\xF0\x9F\x98\x80", "",
      {"\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80"},
      {"\xF0", "\x9F", "\x98", "\x80", "\xF0", "\x9F", "\x98", "\x80"});
  expect_ok_and_fail(LongNeedleHaystack(), LongNeedle(),
                     {Filler(), Filler(), "x"}, {Filler(), Filler(), "x"});
}

TEST(SplitMaxElementsTest, ErrorsAndCapacityHandling) {
  std::vector<absl::string_view> views;
  std::vector<std::string> strings;
  absl::Status error;

  // Negative max_elements returns INTERNAL error and clears out.
  views = {"stale"};
  EXPECT_FALSE(SplitUtf8("a,b", ",", -1, &views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("must be non-negative")));
  EXPECT_THAT(views, IsEmpty());

  strings = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(SplitBytes("a,b", ",", -1, &strings, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("must be non-negative")));
  EXPECT_THAT(strings, IsEmpty());

  // Invalid UTF-8 delimiter still reports invalid delimiter even with limit 0
  // and clears out.
  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8("abc", "\xA4", 0, &views, &error));
  EXPECT_THAT(
      error,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Delimiter in SPLIT function is not a valid UTF-8 string")));
  EXPECT_THAT(views, IsEmpty());

  // Invalid UTF-8 input with empty delimiter reports bad UTF-8 and clears out.
  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8("a\xFF", "", 10, &views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange,
                              HasSubstr("not valid UTF-8")));
  EXPECT_THAT(views, IsEmpty());

  // Large empty-delimiter input exceeding max_elements rejects before
  // allocating any elements.
  const std::string large_input(10000, 'a');
  std::vector<absl::string_view> fresh_views;
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8(large_input, "", 100, &fresh_views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kResourceExhausted,
                              HasSubstr("exceeds the maximum allowed")));
  EXPECT_THAT(fresh_views, IsEmpty());
  EXPECT_EQ(fresh_views.capacity(), 0);

  error = absl::OkStatus();
  EXPECT_FALSE(SplitBytes(large_input, "", 100, &fresh_views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kResourceExhausted,
                              HasSubstr("exceeds the maximum allowed")));
  EXPECT_THAT(fresh_views, IsEmpty());
  EXPECT_EQ(fresh_views.capacity(), 0);

  // Exceeding a limit above the retained capacity threshold releases capacity.
  const std::string many_commas(6000, ',');
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8(many_commas, ",", 5000, &views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kResourceExhausted,
                              HasSubstr("exceeds the maximum allowed")));
  EXPECT_THAT(views, IsEmpty());
  EXPECT_EQ(views.capacity(), 0);

  // An outlier successful split releases oversized capacity on the next call
  // across both 5-argument and 4-argument SplitUtf8/SplitBytes variants.
  auto expect_capacity_released = [&](auto large_split, auto small_split) {
    std::vector<absl::string_view> buf;
    absl::Status status;
    EXPECT_TRUE(large_split(&buf, &status));
    GOOGLESQL_EXPECT_OK(status);
    EXPECT_EQ(buf.size(), 6001);
    EXPECT_GT(buf.capacity(), 4096);

    EXPECT_TRUE(small_split(&buf, &status));
    GOOGLESQL_EXPECT_OK(status);
    EXPECT_THAT(buf, ElementsAre("a", "b"));
    EXPECT_LE(buf.capacity(), 4096);
  };

  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitUtf8(many_commas, ",", 7000, out, err);
      },
      [](auto* out, absl::Status* err) {
        return SplitUtf8("a,b", ",", 10, out, err);
      });
  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitBytes(many_commas, ",", 7000, out, err);
      },
      [](auto* out, absl::Status* err) {
        return SplitBytes("a,b", ",", 10, out, err);
      });
  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitUtf8(many_commas, ",", out, err);
      },
      [](auto* out, absl::Status* err) {
        return SplitUtf8("a,b", ",", out, err);
      });
  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitBytes(many_commas, ",", out, err);
      },
      [](auto* out, absl::Status* err) {
        return SplitBytes("a,b", ",", out, err);
      });
  const SubstringSearcher comma_searcher(",");
  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitUtf8WithSearcher(many_commas, comma_searcher, out, err);
      },
      [&](auto* out, absl::Status* err) {
        return SplitUtf8WithSearcher("a,b", comma_searcher, out, err);
      });
  expect_capacity_released(
      [&](auto* out, absl::Status* err) {
        return SplitBytesWithSearcher(many_commas, comma_searcher, out, err);
      },
      [&](auto* out, absl::Status* err) {
        return SplitBytesWithSearcher("a,b", comma_searcher, out, err);
      });

  // 4-argument overloads also clear stale elements on error.
  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8("abc", "\xA4", &views, &error));
  EXPECT_THAT(
      error,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Delimiter in SPLIT function is not a valid UTF-8 string")));
  EXPECT_THAT(views, IsEmpty());

  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(SplitUtf8("a\xFF", "", &views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange,
                              HasSubstr("not valid UTF-8")));
  EXPECT_THAT(views, IsEmpty());

  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(
      SplitUtf8WithSearcher("abc", SubstringSearcher("\xA4"), &views, &error));
  EXPECT_THAT(
      error,
      StatusIs(absl::StatusCode::kOutOfRange,
               HasSubstr(
                   "Delimiter in SPLIT function is not a valid UTF-8 string")));
  EXPECT_THAT(views, IsEmpty());

  views = {"stale"};
  error = absl::OkStatus();
  EXPECT_FALSE(
      SplitUtf8WithSearcher("a\xFF", SubstringSearcher(""), &views, &error));
  EXPECT_THAT(error, StatusIs(absl::StatusCode::kOutOfRange,
                              HasSubstr("not valid UTF-8")));
  EXPECT_THAT(views, IsEmpty());
}

}  // anonymous namespace
}  // namespace functions
}  // namespace googlesql

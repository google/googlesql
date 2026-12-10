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

#include "googlesql/public/functions/jaro_winkler.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include "googlesql/base/testing/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace functions {
namespace {

using ::testing::DoubleNear;
using ::testing::HasSubstr;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// The tolerance for similarities that the tests derive from the definition of
// the Jaro-Winkler similarity.
constexpr double kTolerance = 1e-9;

// Returns `piece` repeated `count` times.
std::string Repeat(absl::string_view piece, size_t count) {
  std::string repeated;
  repeated.reserve(piece.size() * count);
  for (size_t i = 0; i < count; ++i) {
    repeated.append(piece.data(), piece.size());
  }
  return repeated;
}

struct JaroWinklerSimilarityParam {
  std::string text1;
  std::string text2;
  double expected_output = 0.0;
  double expected_bytes_output = 0.0;

  JaroWinklerSimilarityParam(absl::string_view text1, absl::string_view text2,
                             double expected_output)
      : text1(text1),
        text2(text2),
        expected_output(expected_output),
        expected_bytes_output(expected_output) {}
  JaroWinklerSimilarityParam(absl::string_view text1, absl::string_view text2,
                             double expected_output,
                             double expected_bytes_output)
      : text1(text1),
        text2(text2),
        expected_output(expected_output),
        expected_bytes_output(expected_bytes_output) {}
};

class JaroWinklerSimilarityParamTest
    : public ::testing::TestWithParam<JaroWinklerSimilarityParam> {};

TEST_P(JaroWinklerSimilarityParamTest, JaroWinklerSimilarity) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      double result, JaroWinklerSimilarity(GetParam().text1, GetParam().text2));
  EXPECT_NEAR(result, GetParam().expected_output, 1e-6)
      << "For JaroWinklerSimilarity(" << GetParam().text1 << ", "
      << GetParam().text2 << ")";

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      double result_bytes,
      JaroWinklerSimilarityBytes(GetParam().text1, GetParam().text2));
  EXPECT_NEAR(result_bytes, GetParam().expected_bytes_output, 1e-6)
      << "For JaroWinklerSimilarityBytes(" << GetParam().text1 << ", "
      << GetParam().text2 << ")";
}

INSTANTIATE_TEST_SUITE_P(
    JaroWinklerSimilarity, JaroWinklerSimilarityParamTest,
    testing::Values(
        JaroWinklerSimilarityParam("MARHTA", "MARTHA", 0.961111),
        JaroWinklerSimilarityParam("DWAYNE", "DUANE", 0.84),
        JaroWinklerSimilarityParam("DIXON", "DICKSONX", 0.813333),
        JaroWinklerSimilarityParam("HELLO", "HELLO", 1.0),
        JaroWinklerSimilarityParam("A", "A", 1.0),
        JaroWinklerSimilarityParam("", "", 1.0),
        JaroWinklerSimilarityParam("", "A", 0.0),
        JaroWinklerSimilarityParam("ABC", "XYZ", 0.0),
        JaroWinklerSimilarityParam("A😀B", "A😁B", 0.8, 0.933333),
        JaroWinklerSimilarityParam("你好", "再见", 0.0, 0.0),
        JaroWinklerSimilarityParam("中国", "中文", 0.666667, 0.666667),
        JaroWinklerSimilarityParam("A中B", "A国B", 0.8, 0.6),
        // Longer names from Winkler's papers.
        JaroWinklerSimilarityParam("SHACKLEFORD", "SHACKELFORD", 0.981818),
        JaroWinklerSimilarityParam("DUNNINGHAM", "CUNNIGHAM", 0.896296),
        JaroWinklerSimilarityParam("NICHLESON", "NICHULSON", 0.955556),
        JaroWinklerSimilarityParam("JERALDINE", "GERALDINE", 0.925926),
        // Only one of the inputs has a non-ASCII character.
        JaroWinklerSimilarityParam("cafe", "café", 0.883333, 0.848333)));

TEST(JaroWinklerSimilarity, CustomParameters) {
  // Jaro similarity of "MARHTA" and "MARTHA" is 0.944444.
  // Common prefix is "MAR" (length 3).

  // Test custom prefix_scaling_factor = 0.2
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result,
        JaroWinklerSimilarity("MARHTA", "MARTHA",
                              /*prefix_scaling_factor=*/0.2,
                              /*prefix_boost_threshold=*/std::nullopt));
    EXPECT_NEAR(result, 0.977778, 1e-5);

    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result_bytes,
        JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                   /*prefix_scaling_factor=*/0.2,
                                   /*prefix_boost_threshold=*/std::nullopt));
    EXPECT_NEAR(result_bytes, 0.977778, 1e-5);
  }

  // Test custom prefix_boost_threshold = 0.95 (no boost awarded because
  // 0.944444 < 0.95)
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result,
        JaroWinklerSimilarity("MARHTA", "MARTHA",
                              /*prefix_scaling_factor=*/std::nullopt,
                              /*prefix_boost_threshold=*/0.95));
    EXPECT_NEAR(result, 0.944444, 1e-5);

    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result_bytes,
        JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                   /*prefix_scaling_factor=*/std::nullopt,
                                   /*prefix_boost_threshold=*/0.95));
    EXPECT_NEAR(result_bytes, 0.944444, 1e-5);
  }

  // Test custom prefix_boost_threshold = 0.90 (boost awarded because
  // 0.944444 >= 0.90)
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result,
        JaroWinklerSimilarity("MARHTA", "MARTHA",
                              /*prefix_scaling_factor=*/std::nullopt,
                              /*prefix_boost_threshold=*/0.90));
    EXPECT_NEAR(result, 0.961111, 1e-5);

    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result_bytes,
        JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                   /*prefix_scaling_factor=*/std::nullopt,
                                   /*prefix_boost_threshold=*/0.90));
    EXPECT_NEAR(result_bytes, 0.961111, 1e-5);
  }

  // Test custom scaling factor 0.2 and boost threshold 0.90 together
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result, JaroWinklerSimilarity("MARHTA", "MARTHA",
                                             /*prefix_scaling_factor=*/0.2,
                                             /*prefix_boost_threshold=*/0.90));
    EXPECT_NEAR(result, 0.977778, 1e-5);

    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        double result_bytes,
        JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                   /*prefix_scaling_factor=*/0.2,
                                   /*prefix_boost_threshold=*/0.90));
    EXPECT_NEAR(result_bytes, 0.977778, 1e-5);
  }
}

TEST(JaroWinklerSimilarity, InvalidParameters) {
  // prefix_scaling_factor range is [0, 0.25]
  EXPECT_THAT(JaroWinklerSimilarity("MARHTA", "MARTHA",
                                    /*prefix_scaling_factor=*/-0.01,
                                    /*prefix_boost_threshold=*/std::nullopt),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("MARHTA", "MARTHA",
                                    /*prefix_scaling_factor=*/0.26,
                                    /*prefix_boost_threshold=*/std::nullopt),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarity(
          "MARHTA", "MARTHA",
          /*prefix_scaling_factor=*/std::numeric_limits<double>::quiet_NaN(),
          /*prefix_boost_threshold=*/std::nullopt),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                 /*prefix_scaling_factor=*/-0.01,
                                 /*prefix_boost_threshold=*/std::nullopt),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                 /*prefix_scaling_factor=*/0.26,
                                 /*prefix_boost_threshold=*/std::nullopt),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarityBytes(
          "MARHTA", "MARTHA",
          /*prefix_scaling_factor=*/std::numeric_limits<double>::quiet_NaN(),
          /*prefix_boost_threshold=*/std::nullopt),
      StatusIs(absl::StatusCode::kOutOfRange));

  // prefix_boost_threshold range is [0, 1]
  EXPECT_THAT(JaroWinklerSimilarity("MARHTA", "MARTHA",
                                    /*prefix_scaling_factor=*/std::nullopt,
                                    /*prefix_boost_threshold=*/-0.01),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("MARHTA", "MARTHA",
                                    /*prefix_scaling_factor=*/std::nullopt,
                                    /*prefix_boost_threshold=*/1.01),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarity(
          "MARHTA", "MARTHA",
          /*prefix_scaling_factor=*/std::nullopt,
          /*prefix_boost_threshold=*/std::numeric_limits<double>::quiet_NaN()),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                         /*prefix_scaling_factor=*/std::nullopt,
                                         /*prefix_boost_threshold=*/-0.01),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarityBytes("MARHTA", "MARTHA",
                                         /*prefix_scaling_factor=*/std::nullopt,
                                         /*prefix_boost_threshold=*/1.01),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarityBytes(
          "MARHTA", "MARTHA",
          /*prefix_scaling_factor=*/std::nullopt,
          /*prefix_boost_threshold=*/std::numeric_limits<double>::quiet_NaN()),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JaroWinklerSimilarity, InputSizeLimit) {
  EXPECT_EQ(internal::kJaroWinklerMaxInputSize,
            std::numeric_limits<int32_t>::max());

  // Exact byte limit is accepted for ASCII STRING, multi-byte STRING, and
  // BYTES. Multi-byte characters count by byte length, not code-point count
  // ("ééé" is 3 code points / 6 bytes).
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abcdef", "abcdef", std::nullopt, std::nullopt, 6),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "ééé", "ééé", std::nullopt, std::nullopt, 6),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(internal::JaroWinklerSimilarityBytesWithMaxInputSize(
                  "abcdef", "abcdef", std::nullopt, std::nullopt, 6),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));

  // Exceeding the limit in either or both arguments returns kOutOfRange.
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abcdefg", "abc", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abc", "abcdefg", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abcdefg", "abcdefg", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "ééé", "éé", std::nullopt, std::nullopt, 5),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 5 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "éé", "ééé", std::nullopt, std::nullopt, 5),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 5 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityBytesWithMaxInputSize(
                  "abcdefg", "abc", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityBytesWithMaxInputSize(
                  "abc", "abcdefg", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));

  // Size validation runs before UTF-8 decoding.
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abcdef\xff", "abc", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abc", "abcdef\xff", std::nullopt, std::nullopt, 6),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 6 bytes")));

  // Zero-byte limit still accepts empty strings and rejects non-empty ones.
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "", "", std::nullopt, std::nullopt, 0),
              IsOkAndHolds(1.0));
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "a", "", std::nullopt, std::nullopt, 0),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 0 bytes")));
  EXPECT_THAT(internal::JaroWinklerSimilarityBytesWithMaxInputSize(
                  "", "a", std::nullopt, std::nullopt, 0),
              StatusIs(absl::StatusCode::kOutOfRange,
                       HasSubstr("The input size must be at most 0 bytes")));

  // Larger caps are clamped to kJaroWinklerMaxInputSize without error on valid
  // inputs.
  EXPECT_THAT(internal::JaroWinklerSimilarityWithMaxInputSize(
                  "abc", "abc", std::nullopt, std::nullopt,
                  std::numeric_limits<size_t>::max()),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, InvalidUtf8) {
  EXPECT_THAT(JaroWinklerSimilarity("abc\xff", "abc"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("abc", "abc\xff"),
              StatusIs(absl::StatusCode::kOutOfRange));
  // Truncated 2-, 3-, and 4-byte UTF-8 sequences.
  EXPECT_THAT(JaroWinklerSimilarity("caf\xc3", "café"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("abc\xe4\xb8", "abc"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("abc", "abc\xf0\x9f\x98"),
              StatusIs(absl::StatusCode::kOutOfRange));
  // Lone trail byte, overlong encoding, UTF-16 surrogate, and > U+10FFFF.
  EXPECT_THAT(JaroWinklerSimilarity("\x80", "a"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("\xc0\xaf", "/"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("\xed\xa0\x80", "a"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(JaroWinklerSimilarity("a", "\xf4\x90\x80\x80"),
              StatusIs(absl::StatusCode::kOutOfRange));
  // Long inputs paired with pure ASCII in either position still validate UTF-8.
  EXPECT_THAT(
      JaroWinklerSimilarity(Repeat("a", 100) + "\xff", Repeat("a", 100)),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarity(Repeat("a", 100), Repeat("a", 100) + "\xff"),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(
      JaroWinklerSimilarity(Repeat("é", 100), Repeat("é", 100) + "\xff"),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JaroWinklerSimilarity, BytesDoNotHaveToBeValidUtf8) {
  EXPECT_THAT(JaroWinklerSimilarityBytes("abc\xff", "abc\xff"),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarityBytes(Repeat("a", 100) + "\xff",
                                         Repeat("a", 100) + "\xff"),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, EmbeddedNullBytes) {
  // Short inputs (scan path): differ only after an embedded NUL byte.
  const std::string short1("ab\0cde", 6);
  const std::string short2("ab\0cxy", 6);
  EXPECT_THAT(JaroWinklerSimilarity(short1, short2),
              IsOkAndHolds(DoubleNear(13.0 / 15.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarityBytes(short1, short2),
              IsOkAndHolds(DoubleNear(13.0 / 15.0, kTolerance)));

  // Longer ASCII / BYTES inputs (cursor path with std::memchr): swapped
  // characters after an embedded NUL byte.
  const std::string long1 =
      absl::StrCat(Repeat("a", 10), absl::string_view("\0bcdef", 6));
  const std::string long2 =
      absl::StrCat(Repeat("a", 10), absl::string_view("\0bcdfe", 6));
  EXPECT_THAT(JaroWinklerSimilarity(long1, long1),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(long1, long2),
              IsOkAndHolds(DoubleNear(1.0 - 0.2 / 16.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarityBytes(long1, long2),
              IsOkAndHolds(DoubleNear(1.0 - 0.2 / 16.0, kTolerance)));

  // Longer ASCII / BYTES inputs that match through the NUL byte and diverge
  // after it (9 of 16 bytes match, 4-byte common prefix).
  const std::string diverge1 =
      absl::StrCat(Repeat("a", 8), absl::string_view("\0", 1), Repeat("b", 7));
  const std::string diverge2 =
      absl::StrCat(Repeat("a", 8), absl::string_view("\0", 1), Repeat("c", 7));
  EXPECT_THAT(JaroWinklerSimilarity(diverge1, diverge2),
              IsOkAndHolds(DoubleNear(0.825, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarityBytes(diverge1, diverge2),
              IsOkAndHolds(DoubleNear(0.825, kTolerance)));

  // Longer non-ASCII STRING inputs (queue path) containing embedded NUL bytes.
  const std::string utf8_null1 = absl::StrCat(
      Repeat("é", 20), absl::string_view("\0", 1), Repeat("中", 3), "😀a");
  const std::string utf8_null2 = absl::StrCat(
      Repeat("é", 20), absl::string_view("\0", 1), Repeat("中", 3), "a😀");
  EXPECT_THAT(JaroWinklerSimilarity(utf8_null1, utf8_null2),
              IsOkAndHolds(DoubleNear(1.0 - 0.2 / 26.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, AllByteValues) {
  std::string all_bytes(256, '\0');
  for (size_t i = 0; i < 256; ++i) {
    all_bytes[i] = static_cast<char>(i);
  }
  EXPECT_THAT(JaroWinklerSimilarityBytes(all_bytes, all_bytes),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));

  // Swap the last two high bytes (0xFE and 0xFF); 4-byte common prefix.
  std::string swapped_end = all_bytes;
  std::swap(swapped_end[254], swapped_end[255]);
  EXPECT_THAT(JaroWinklerSimilarityBytes(all_bytes, swapped_end),
              IsOkAndHolds(DoubleNear(1.0 - 0.2 / 256.0, kTolerance)));

  // Swap the first two bytes (0x00 and 0x01); no common prefix.
  std::string swapped_start = all_bytes;
  std::swap(swapped_start[0], swapped_start[1]);
  EXPECT_THAT(JaroWinklerSimilarityBytes(all_bytes, swapped_start),
              IsOkAndHolds(DoubleNear(1.0 - 1.0 / 768.0, kTolerance)));

  // Disjoint high-byte ranges (0x80..0xBF vs 0xC0..0xFF).
  const absl::string_view high_first =
      absl::string_view(all_bytes).substr(128, 64);
  const absl::string_view high_second =
      absl::string_view(all_bytes).substr(192, 64);
  EXPECT_THAT(JaroWinklerSimilarityBytes(high_first, high_second),
              IsOkAndHolds(0.0));
}

TEST(JaroWinklerSimilarity, ThresholdBoundaries) {
  // Exact boundary between scan (<= 10) and cursors (> 10) for BYTES and ASCII.
  for (size_t size : {size_t{10}, size_t{11}}) {
    const std::string s1 = absl::StrCat(Repeat("a", size - 2), "bc");
    const std::string s2 = absl::StrCat(Repeat("a", size - 2), "cb");
    const double expected = 1.0 - 0.2 / size;
    EXPECT_THAT(JaroWinklerSimilarityBytes(s1, s2),
                IsOkAndHolds(DoubleNear(expected, kTolerance)))
        << "size=" << size;
    EXPECT_THAT(JaroWinklerSimilarity(s1, s2),
                IsOkAndHolds(DoubleNear(expected, kTolerance)))
        << "size=" << size;
  }

  // Exact boundary between scan (<= 24) and queues (> 24) for non-ASCII STRING.
  for (size_t size : {size_t{24}, size_t{25}}) {
    const std::string s1 = absl::StrCat(Repeat("é", size - 2), "中😀");
    const std::string s2 = absl::StrCat(Repeat("é", size - 2), "😀中");
    const double expected = 1.0 - 0.2 / size;
    EXPECT_THAT(JaroWinklerSimilarity(s1, s2),
                IsOkAndHolds(DoubleNear(expected, kTolerance)))
        << "size=" << size;
  }

  // Multi-byte string whose byte length exceeds 24 (45 bytes) while its
  // code-point count is 12 (stays on the scan path).
  const std::string emoji1 = absl::StrCat(Repeat("😀", 10), "é中");
  const std::string emoji2 = absl::StrCat(Repeat("😀", 10), "中é");
  EXPECT_THAT(JaroWinklerSimilarity(emoji1, emoji2),
              IsOkAndHolds(DoubleNear(1.0 - 0.2 / 12.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, MixedAsciiAndNonAsciiLongStrings) {
  // One input is pure ASCII and the other is non-ASCII, above 24 code points,
  // forcing UTF-8 decoding and the queue matcher for both argument orders.
  const std::string ascii25 = absl::StrCat(Repeat("a", 24), "b");
  const std::string non_ascii25 = absl::StrCat(Repeat("a", 24), "é");
  EXPECT_THAT(JaroWinklerSimilarity(ascii25, non_ascii25),
              IsOkAndHolds(DoubleNear(0.984, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(non_ascii25, ascii25),
              IsOkAndHolds(DoubleNear(0.984, kTolerance)));

  // Mixed pair with a transposition at the end (26 of 27 code points match,
  // 1 transposition, 4-character common prefix).
  const std::string ascii27 = absl::StrCat(Repeat("a", 25), "bc");
  const std::string non_ascii27 = absl::StrCat(Repeat("a", 24), "écb");
  const double expected_jaro = (26.0 / 27.0 + 26.0 / 27.0 + 25.0 / 26.0) / 3.0;
  const double expected_jw = expected_jaro + 0.4 * (1.0 - expected_jaro);
  EXPECT_THAT(JaroWinklerSimilarity(ascii27, non_ascii27),
              IsOkAndHolds(DoubleNear(expected_jw, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(non_ascii27, ascii27),
              IsOkAndHolds(DoubleNear(expected_jw, kTolerance)));
}

TEST(JaroWinklerSimilarity, CustomParametersOnLongInputs) {
  // 30 items (> 10 bytes and > 24 code points): 4 matching prefix items,
  // 26 disjoint trailing items. Jaro = (4/30 + 4/30 + 1) / 3 = 19/45.
  constexpr double kJaro = 19.0 / 45.0;
  constexpr double kBoostedDefaultScale = kJaro + 0.4 * (1.0 - kJaro);

  const std::string ascii1 = absl::StrCat(Repeat("a", 4), Repeat("b", 26));
  const std::string ascii2 = absl::StrCat(Repeat("a", 4), Repeat("c", 26));
  const std::string utf8_1 = absl::StrCat(Repeat("é", 4), Repeat("中", 26));
  const std::string utf8_2 = absl::StrCat(Repeat("é", 4), Repeat("😀", 26));

  // Below default threshold 0.7 -> no boost.
  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii1, ascii2),
              IsOkAndHolds(DoubleNear(kJaro, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(ascii1, ascii2),
              IsOkAndHolds(DoubleNear(kJaro, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(utf8_1, utf8_2),
              IsOkAndHolds(DoubleNear(kJaro, kTolerance)));

  // Lower threshold 0.4 -> default scaling factor 0.1 boosts the score.
  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii1, ascii2, std::nullopt, 0.4),
              IsOkAndHolds(DoubleNear(kBoostedDefaultScale, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(ascii1, ascii2, std::nullopt, 0.4),
              IsOkAndHolds(DoubleNear(kBoostedDefaultScale, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(utf8_1, utf8_2, std::nullopt, 0.4),
              IsOkAndHolds(DoubleNear(kBoostedDefaultScale, kTolerance)));

  // Maximum scaling factor 0.25 with 4-item prefix and threshold 0.4 -> 1.0.
  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii1, ascii2, 0.25, 0.4),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(ascii1, ascii2, 0.25, 0.4),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(utf8_1, utf8_2, 0.25, 0.4),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));

  // Zero scaling factor or threshold 1.0 -> no boost.
  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii1, ascii2, 0.0, 0.0),
              IsOkAndHolds(DoubleNear(kJaro, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(utf8_1, utf8_2, 0.25, 1.0),
              IsOkAndHolds(DoubleNear(kJaro, kTolerance)));
}

// The inputs of the tests below have hundreds of thousands to a million
// characters. Comparing every character of one input with every character of
// the other one would take minutes for each of them.
TEST(JaroWinklerSimilarity, VeryLongInputsWithoutCommonCharacters) {
  constexpr size_t kSize = 1000000;

  EXPECT_THAT(
      JaroWinklerSimilarityBytes(Repeat("a", kSize), Repeat("b", kSize)),
      IsOkAndHolds(0.0));
  EXPECT_THAT(JaroWinklerSimilarity(Repeat("a", kSize), Repeat("b", kSize)),
              IsOkAndHolds(0.0));
  EXPECT_THAT(JaroWinklerSimilarity(Repeat("é", kSize), Repeat("中", kSize)),
              IsOkAndHolds(0.0));
}

TEST(JaroWinklerSimilarity, VeryLongEqualInputs) {
  constexpr size_t kSize = 1000000;
  const std::string ascii = Repeat("a", kSize);
  const std::string non_ascii = Repeat("é", kSize);

  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii, ascii),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(ascii, ascii),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(non_ascii, non_ascii),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, VeryLongTransposedInputs) {
  constexpr size_t kSize = 300000;
  const std::string ascii_abc = Repeat("abc", kSize / 3);
  const std::string ascii_bca = Repeat("bca", kSize / 3);
  const std::string utf8_abc = Repeat("é中😀", kSize / 3);
  const std::string utf8_bca = Repeat("中😀é", kSize / 3);

  EXPECT_THAT(JaroWinklerSimilarityBytes(ascii_abc, ascii_bca),
              IsOkAndHolds(DoubleNear(5.0 / 6.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(ascii_abc, ascii_bca),
              IsOkAndHolds(DoubleNear(5.0 / 6.0, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(utf8_abc, utf8_bca),
              IsOkAndHolds(DoubleNear(5.0 / 6.0, kTolerance)));
}

TEST(JaroWinklerSimilarity, AsymmetricShortAndLongInputs) {
  // All 4 items of the shorter input match at the start (exercises indexing
  // the shorter input and early exit once all shorter-input items match).
  constexpr size_t kLongSize = 100000;
  const std::string short_utf8 = Repeat("é", 4);
  const std::string long_utf8 =
      absl::StrCat(Repeat("é", 4), Repeat("中", kLongSize - 4));
  constexpr double kExpectedPrefixMatch = (2.0 + 4.0 / kLongSize) / 3.0;
  EXPECT_THAT(JaroWinklerSimilarity(short_utf8, long_utf8),
              IsOkAndHolds(DoubleNear(kExpectedPrefixMatch, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(long_utf8, short_utf8),
              IsOkAndHolds(DoubleNear(kExpectedPrefixMatch, kTolerance)));

  // Exact reachability boundary for asymmetric lengths: short=6, long=100,
  // search_range=49. Position 5 in short can match position 54 (= 6 + 49 - 1)
  // in long, but not position 55 (= 6 + 49).
  const std::string short_end = absl::StrCat(Repeat("中", 5), "é");
  const std::string long_at_edge =
      absl::StrCat(Repeat("😀", 54), "é", Repeat("😀", 45));
  const std::string long_past_edge =
      absl::StrCat(Repeat("😀", 55), "é", Repeat("😀", 44));
  constexpr double kExpectedSingleEdgeMatch =
      (1.0 / 6.0 + 1.0 / 100.0 + 1.0) / 3.0;
  EXPECT_THAT(JaroWinklerSimilarity(short_end, long_at_edge),
              IsOkAndHolds(DoubleNear(kExpectedSingleEdgeMatch, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(long_at_edge, short_end),
              IsOkAndHolds(DoubleNear(kExpectedSingleEdgeMatch, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(short_end, long_past_edge),
              IsOkAndHolds(0.0));
  EXPECT_THAT(JaroWinklerSimilarity(long_past_edge, short_end),
              IsOkAndHolds(0.0));

  // Asymmetric inputs with transpositions in both argument orders: all 6 items
  // match in 3 swapped pairs (3 transpositions, no common prefix),
  // Jaro = (1 + 6/100 + 3/6) / 3 = 0.52.
  const std::string short_swap = "é中😀aé中";
  const std::string long_swap = absl::StrCat("中éa😀中é", Repeat("x", 94));
  EXPECT_THAT(JaroWinklerSimilarity(short_swap, long_swap),
              IsOkAndHolds(DoubleNear(0.52, kTolerance)));
  EXPECT_THAT(JaroWinklerSimilarity(long_swap, short_swap),
              IsOkAndHolds(DoubleNear(0.52, kTolerance)));
}

absl::StatusOr<double> SimilarityOfStrings(absl::string_view s0,
                                           absl::string_view s1) {
  return JaroWinklerSimilarity(s0, s1);
}

absl::StatusOr<double> SimilarityOfBytes(absl::string_view s0,
                                         absl::string_view s1) {
  return JaroWinklerSimilarityBytes(s0, s1);
}

// The tests below compare inputs that are made of three different characters.
// The expected similarities follow from the definition of the Jaro-Winkler
// similarity, and are the same for any three characters.
struct ThreeCharacters {
  std::string name;
  // Compares two strings character by character.
  absl::StatusOr<double> (*similarity)(absl::string_view, absl::string_view);
  std::string a;
  std::string b;
  std::string c;
};

// The sizes of the inputs, in characters. The library finds the matches of
// short and of long inputs in different ways (see FindMatches() in
// jaro_winkler.cc), so the tests go through many sizes on both sides of its
// limits. All sizes are multiples of 6, so that the tests can split the inputs
// into halves and into groups of three characters.
constexpr size_t kInputSizes[] = {6, 12, 18, 24, 30, 36, 42, 48, 60, 96, 600};

class JaroWinklerSimilarityPatternTest
    : public testing::TestWithParam<std::tuple<ThreeCharacters, size_t>> {};

// Returns `size` characters: `character` at `position`, and `filler` at all
// other positions.
std::string OneCharacterAt(size_t position, absl::string_view character,
                           absl::string_view filler, size_t size) {
  return absl::StrCat(Repeat(filler, position), character,
                      Repeat(filler, size - position - 1));
}

// Returns the similarity of two inputs of `size` characters in which a single
// pair of characters matches: (1 / size + 1 / size + 1) / 3. This is too low
// for the prefix bonus.
double SimilarityOfSingleMatch(size_t size) { return (2.0 / size + 1) / 3; }

TEST_P(JaroWinklerSimilarityPatternTest, EqualInputs) {
  const auto& [characters, size] = GetParam();
  const std::string input = Repeat(characters.a, size);

  EXPECT_THAT(characters.similarity(input, input),
              IsOkAndHolds(DoubleNear(1.0, kTolerance)));
}

TEST_P(JaroWinklerSimilarityPatternTest, InputsWithoutCommonCharacters) {
  const auto& [characters, size] = GetParam();

  EXPECT_THAT(characters.similarity(Repeat(characters.a, size),
                                    Repeat(characters.b, size)),
              IsOkAndHolds(0.0));
}

// Every character of the shorter input matches, and the matches are in the
// same order in both inputs. The Jaro similarity is (1 + 1/2 + 1) / 3 = 5/6,
// and the common prefix of four characters adds 0.1 * 4 * (1 - 5/6).
TEST_P(JaroWinklerSimilarityPatternTest, OneInputIsHalfOfTheOther) {
  const auto& [characters, size] = GetParam();

  EXPECT_THAT(characters.similarity(Repeat(characters.a, size),
                                    Repeat(characters.a, 2 * size)),
              IsOkAndHolds(DoubleNear(0.9, kTolerance)));
  EXPECT_THAT(characters.similarity(Repeat(characters.a, 2 * size),
                                    Repeat(characters.a, size)),
              IsOkAndHolds(DoubleNear(0.9, kTolerance)));
}

// All characters match, and none of the matches is in the same order in both
// inputs, which makes size / 2 transpositions. The Jaro similarity is
// (1 + 1 + 1/2) / 3 = 5/6. The inputs have no common prefix.
TEST_P(JaroWinklerSimilarityPatternTest, RotatedGroupsOfCharacters) {
  const auto& [characters, size] = GetParam();
  const std::string abc =
      absl::StrCat(characters.a, characters.b, characters.c);
  const std::string bca =
      absl::StrCat(characters.b, characters.c, characters.a);

  EXPECT_THAT(
      characters.similarity(Repeat(abc, size / 3), Repeat(bca, size / 3)),
      IsOkAndHolds(DoubleNear(5.0 / 6, kTolerance)));
}

// All characters match, and the last two of them are swapped, which makes one
// transposition. The Jaro similarity is (1 + 1 + (size - 1) / size) / 3, that
// is 1 - 1 / (3 * size), and the common prefix of four characters adds
// 0.1 * 4 / (3 * size).
TEST_P(JaroWinklerSimilarityPatternTest, SwappedCharactersAtTheEnd) {
  const auto& [characters, size] = GetParam();
  const std::string prefix = Repeat(characters.a, size - 2);

  EXPECT_THAT(
      characters.similarity(absl::StrCat(prefix, characters.b, characters.c),
                            absl::StrCat(prefix, characters.c, characters.b)),
      IsOkAndHolds(DoubleNear(1 - 0.2 / size, kTolerance)));
}

// Characters match if they are at most size / 2 - 1 positions apart.
TEST_P(JaroWinklerSimilarityPatternTest, MatchAtTheEdgeOfTheSearchRange) {
  const auto& [characters, size] = GetParam();
  const size_t search_range = size / 2 - 1;
  const std::string first = OneCharacterAt(0, characters.a, characters.b, size);
  const std::string second =
      OneCharacterAt(search_range, characters.a, characters.c, size);

  EXPECT_THAT(
      characters.similarity(first, second),
      IsOkAndHolds(DoubleNear(SimilarityOfSingleMatch(size), kTolerance)));
  EXPECT_THAT(
      characters.similarity(second, first),
      IsOkAndHolds(DoubleNear(SimilarityOfSingleMatch(size), kTolerance)));
}

TEST_P(JaroWinklerSimilarityPatternTest, NoMatchOutsideTheSearchRange) {
  const auto& [characters, size] = GetParam();
  const size_t search_range = size / 2 - 1;
  const std::string first = OneCharacterAt(0, characters.a, characters.b, size);
  const std::string second =
      OneCharacterAt(search_range + 1, characters.a, characters.c, size);

  EXPECT_THAT(characters.similarity(first, second), IsOkAndHolds(0.0));
  EXPECT_THAT(characters.similarity(second, first), IsOkAndHolds(0.0));
}

// The first input has `a` at the beginning, which is too far from the `a` of
// the second input, and in the middle, which is close enough.
TEST_P(JaroWinklerSimilarityPatternTest, SecondOfTwoEqualCharactersMatches) {
  const auto& [characters, size] = GetParam();
  const size_t half = size / 2;
  const std::string first =
      absl::StrCat(characters.a, Repeat(characters.b, half - 1), characters.a,
                   Repeat(characters.b, half - 1));
  const std::string second =
      OneCharacterAt(half + 1, characters.a, characters.c, size);

  EXPECT_THAT(
      characters.similarity(first, second),
      IsOkAndHolds(DoubleNear(SimilarityOfSingleMatch(size), kTolerance)));
}

// The second input has `a` at the beginning, which is too far from the `a` of
// the first input, and after the middle, which is close enough.
TEST_P(JaroWinklerSimilarityPatternTest, SkipsEqualCharacterThatIsTooFar) {
  const auto& [characters, size] = GetParam();
  const size_t half = size / 2;
  const std::string first =
      OneCharacterAt(size - 1, characters.a, characters.b, size);
  const std::string second =
      absl::StrCat(characters.a, Repeat(characters.c, half), characters.a,
                   Repeat(characters.c, half - 2));

  EXPECT_THAT(
      characters.similarity(first, second),
      IsOkAndHolds(DoubleNear(SimilarityOfSingleMatch(size), kTolerance)));
}

INSTANTIATE_TEST_SUITE_P(
    JaroWinklerSimilarity, JaroWinklerSimilarityPatternTest,
    testing::Combine(
        testing::Values(
            ThreeCharacters{"Bytes", &SimilarityOfBytes, "a", "b", "c"},
            ThreeCharacters{"AsciiString", &SimilarityOfStrings, "a", "b", "c"},
            ThreeCharacters{"NonAsciiString", &SimilarityOfStrings, "é", "中",
                            "😀"}),
        testing::ValuesIn(kInputSizes)),
    [](const testing::TestParamInfo<
        JaroWinklerSimilarityPatternTest::ParamType>& info) {
      return absl::StrCat(std::get<0>(info.param).name,
                          std::get<1>(info.param));
    });

}  // namespace
}  // namespace functions
}  // namespace googlesql

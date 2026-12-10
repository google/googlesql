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

#include "googlesql/public/collator.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"

namespace googlesql {
using ::absl_testing::StatusIs;
enum class CompareType { kSortKey, kCompare };

class CollatorTest : public ::testing::TestWithParam<CompareType> {
 protected:
  void TestEquals(absl::string_view s1, absl::string_view s2,
                  const GoogleSqlCollator* collator) {
    switch (GetParam()) {
      case CompareType::kCompare: {
        absl::Status error;
        EXPECT_EQ(0, collator->CompareUtf8(s1, s2, &error)) << s1 << "==" << s2;
        GOOGLESQL_EXPECT_OK(error);
        EXPECT_EQ(0, collator->CompareUtf8(s2, s1, &error)) << s2 << "==" << s1;
        GOOGLESQL_EXPECT_OK(error);
        break;
      }
      case CompareType::kSortKey: {
        absl::Cord c1, c2;
        GOOGLESQL_EXPECT_OK(collator->GetSortKeyUtf8(s1, &c1));
        GOOGLESQL_EXPECT_OK(collator->GetSortKeyUtf8(s2, &c2));
        EXPECT_EQ(c1, c2) << s1 << "==" << s2;
        break;
      }
    }
  }

  void TestLessThan(absl::string_view s1, absl::string_view s2,
                    const GoogleSqlCollator* collator) {
    switch (GetParam()) {
      case CompareType::kCompare: {
        absl::Status error;
        EXPECT_EQ(-1, collator->CompareUtf8(s1, s2, &error)) << s1 << "<" << s2;
        GOOGLESQL_EXPECT_OK(error);
        EXPECT_EQ(1, collator->CompareUtf8(s2, s1, &error)) << s1 << ">" << s2;
        GOOGLESQL_EXPECT_OK(error);
        break;
      }

      case CompareType::kSortKey: {
        absl::Cord c1, c2;
        GOOGLESQL_EXPECT_OK(collator->GetSortKeyUtf8(s1, &c1));
        GOOGLESQL_EXPECT_OK(collator->GetSortKeyUtf8(s2, &c2));
        EXPECT_LT(std::string(c1).compare(std::string(c2)), 0)
            << s1 << "<" << s2;
        break;
      }
    }
  }
};

TEST_P(CollatorTest, MakeSqlCollator) {
  const std::vector<std::string> valid_collation_names = {
      "unicode", "en", "zh-cmn", "en_US", "zh_Hans_HK", "zh_Hant_HK",
      "de@collation=phonebook", "binary",
      // Collation names are case insensitive.
      "EN", "EN_us",
      // Collation names with attributes.
      "en:ci", "en_us:cs", "zh_Hans_HK:ci"};
  for (const std::string& name : valid_collation_names) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const GoogleSqlCollator> collator,
                         MakeSqlCollator(name));
    EXPECT_NE(nullptr, collator.get()) << "name=" << name;
  }
}

TEST_P(CollatorTest, MakeSqlCollatorErrors) {
  EXPECT_THAT(MakeSqlCollator({}), StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(MakeSqlCollator(""), StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(MakeSqlCollator(":"), StatusIs(absl::StatusCode::kOutOfRange));

  EXPECT_THAT(MakeSqlCollator(":cs"), StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(MakeSqlCollator("binary:cs"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(MakeSqlCollator("binary:ci"),
              StatusIs(absl::StatusCode::kOutOfRange));

  EXPECT_THAT(MakeSqlCollator("en_US:nonsense_case"),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(MakeSqlCollator("en_US:cs:extra_attr"),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_P(CollatorTest, Comparison) {
  std::unique_ptr<const GoogleSqlCollator> collator;

  // Comparison with "unicode" collation. Is same as the comparison with no
  // collation.
  for (auto name : {"unicode", "binary"}) {
    collator = MakeSqlCollator(name).value();
    ASSERT_NE(collator.get(), nullptr);
    TestEquals("\u205abc", "\u205abc", collator.get());
    TestLessThan("", "a", collator.get());
    TestLessThan("B", "a", collator.get());
    TestLessThan("a", "aa", collator.get());
    TestLessThan("@", "a", collator.get());
    TestLessThan("Case sensitive", "case sensitive", collator.get());
  }
  // Comparison with "unicode:ci" collation.
  collator = MakeSqlCollator("unicode:ci").value();
  ASSERT_NE(collator.get(), nullptr);
  TestLessThan("@", "a", collator.get());
  TestEquals("Case sensitive", "case sensitive", collator.get());
  // Greek.
  TestEquals(absl::StrFormat("%c%c%c", 0xCE, 0x86, 'h'),  // Άh
             absl::StrFormat("%c%c%c", 0xCE, 0xAC, 'h'),  // άh
             collator.get());

  // Comparison with "unicode:cs" collation.
  collator = MakeSqlCollator("unicode:cs").value();
  ASSERT_NE(collator.get(), nullptr);
  TestLessThan("Case sensitive", "case sensitive", collator.get());
  // Greek.
  TestLessThan(absl::StrFormat("%c%c%c", 0xCE, 0x86, 'h'),  // Άh
               absl::StrFormat("%c%c%c", 0xCE, 0xAC, 'h'),  // άh
               collator.get());

  // Comparison with "en_US" collation.
  collator = MakeSqlCollator("en_US").value();
  ASSERT_NE(nullptr, collator.get());
  TestEquals("hello", "hello", collator.get());
  TestLessThan("", "a", collator.get());
  TestLessThan("a", "B", collator.get());
  TestLessThan("a", "aa", collator.get());
  TestLessThan("@", "a", collator.get());
  TestLessThan("case sensitive", "Case sensitive", collator.get());

  // Comparison with "en_US:ci" collation.
  collator = MakeSqlCollator("en_US:ci").value();
  ASSERT_NE(collator.get(), nullptr);
  TestEquals("case sensitive", "Case sensitive", collator.get());

  // Comparison with "en_US:cs" collation.
  collator = MakeSqlCollator("en_US:cs").value();
  ASSERT_NE(collator.get(), nullptr);
  TestLessThan("case sensitive", "Case sensitive", collator.get());

  // Comparison with "cs" collation. cs is Czech. In Czech "ch" is considered
  // as a single character and comes after h.
  collator = MakeSqlCollator("cs").value();
  ASSERT_NE(nullptr, collator.get());
  TestLessThan("h", "ch", collator.get());
  TestLessThan("ci", "h", collator.get());
  TestLessThan("ci", "ch", collator.get());

  // Comparison with "de:ci" collation. de is German.
  collator = MakeSqlCollator("de:ci").value();
  ASSERT_NE(collator.get(), nullptr);
  TestEquals("Ä", "ä", collator.get());

  // Comparison with "de:cs" collation. de is German.
  collator = MakeSqlCollator("de:cs").value();
  ASSERT_NE(collator.get(), nullptr);
  TestLessThan("ä", "Ä", collator.get());

  // Very long string.
  collator = MakeSqlCollator("en_US").value();
  for (int32_t length = 100; length < 10000; ++length) {
    TestEquals(std::string(length, 'a'), std::string(length, 'a'),
               collator.get());
    TestLessThan(std::string(length, 'a'), std::string(length + 1, 'a'),
                 collator.get());
  }
}

INSTANTIATE_TEST_SUITE_P(CollatorTest, CollatorTest,
                         ::testing::Values(
                             CompareType::kSortKey,
                             CompareType::kCompare));

void TestLegacyUnicodeModeIsConstructErr(absl::string_view collation_name,
                                         CollatorLegacyUnicodeMode mode) {
  absl::StatusOr<std::unique_ptr<const GoogleSqlCollator>> collator =
      MakeSqlCollator(collation_name, mode);
  EXPECT_EQ(collator.ok(), false) << collator.status();
}

void TestLegacyUnicodeMode(absl::string_view collation_name,
                           CollatorLegacyUnicodeMode mode,
                           bool expect_is_binary, bool expect_has_icu,
                           bool expect_collated_compare,
                           bool expect_sort_key_ok) {
  absl::StatusOr<std::unique_ptr<const GoogleSqlCollator>> collator =
      MakeSqlCollator(collation_name, mode);
  GOOGLESQL_EXPECT_OK(collator);
  EXPECT_EQ(expect_is_binary, (*collator)->IsBinaryComparison());
  EXPECT_EQ(expect_has_icu, (*collator)->GetIcuCollator() != nullptr);

  absl::Status status;
  if (expect_collated_compare) {
    EXPECT_GT(0, (*collator)->CompareUtf8("ä", "z", &status));
  } else {
    EXPECT_LT(0, (*collator)->CompareUtf8("ä", "z", &status));
  }
  GOOGLESQL_EXPECT_OK(status);

  absl::Cord ignore;
  absl::Status sort_key_status = (*collator)->GetSortKeyUtf8("", &ignore);
  EXPECT_EQ(expect_sort_key_ok, sort_key_status.ok()) << sort_key_status;
  if (expect_sort_key_ok) {
    absl::Cord a_umlaut_sort_key;
    absl::Cord z_sort_key;
    GOOGLESQL_ASSERT_OK((*collator)->GetSortKeyUtf8("ä", &a_umlaut_sort_key));
    GOOGLESQL_ASSERT_OK((*collator)->GetSortKeyUtf8("z", &z_sort_key));
    if (expect_has_icu) {
      EXPECT_GT(0, a_umlaut_sort_key.Compare(z_sort_key));
    } else {
      EXPECT_LT(0, a_umlaut_sort_key.Compare(z_sort_key));
    }
  }
}

TEST_F(CollatorTest, LegacyUnicodeModes) {
  constexpr bool kIsBinary = true;
  constexpr bool kNotBinary = false;
  constexpr bool kHasIcu = true;
  constexpr bool kNoIcu = false;
  constexpr bool kCollatedCompare = true;
  constexpr bool kCodepointCompare = false;
  constexpr bool kSortKeyOk = true;

  auto TestIsErr = TestLegacyUnicodeModeIsConstructErr;
  auto Test = TestLegacyUnicodeMode;
  // clang-format off
  // binary is supported by everything.
  Test("binary", CollatorLegacyUnicodeMode::kError,
       kIsBinary, kNoIcu, kCodepointCompare, kSortKeyOk);
  Test("binary", CollatorLegacyUnicodeMode::kLegacyIcuOnly,
       kIsBinary, kNoIcu, kCodepointCompare, kSortKeyOk);


  // unicode is always the same as binary, except for kError
  TestIsErr("unicode", CollatorLegacyUnicodeMode::kError);
  Test("unicode", CollatorLegacyUnicodeMode::kLegacyIcuOnly,
       kIsBinary, kNoIcu, kCodepointCompare, kSortKeyOk);


  // This is a synonym for 'unicode' in every way.
  TestIsErr("unicode:cs", CollatorLegacyUnicodeMode::kError);
  Test("unicode:cs", CollatorLegacyUnicodeMode::kLegacyIcuOnly,
       kIsBinary, kNoIcu, kCodepointCompare, kSortKeyOk);


  // This is the weird case
  TestIsErr("unicode:ci", CollatorLegacyUnicodeMode::kError);
  Test("unicode:ci", CollatorLegacyUnicodeMode::kLegacyIcuOnly,
       kNotBinary, kHasIcu, kCollatedCompare, kSortKeyOk);


  // Normal case, should perform the same in all cases
  Test("und", CollatorLegacyUnicodeMode::kError,
       kNotBinary, kHasIcu, kCollatedCompare, kSortKeyOk);
  Test("und", CollatorLegacyUnicodeMode::kLegacyIcuOnly,
       kNotBinary, kHasIcu, kCollatedCompare, kSortKeyOk);

  // clang-format on
}

TEST(CollatorInvalidUtf8Test, UnicodeCiReplacesIllFormedSequencesWithFffd) {
  const std::vector<CollatorLegacyUnicodeMode> modes = {
      CollatorLegacyUnicodeMode::kLegacyIcuOnly,
  };
  for (CollatorLegacyUnicodeMode mode : modes) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const GoogleSqlCollator> collator,
                         MakeSqlCollator("unicode:ci", mode));
    auto compare = [&](absl::string_view lhs, absl::string_view rhs) {
      absl::Status status;
      const int64_t cmp = collator->CompareUtf8(lhs, rhs, &status);
      GOOGLESQL_EXPECT_OK(status) << "mode=" << static_cast<int>(mode);
      return cmp;
    };

    // Short/truncated ill-formed UTF-8 sequences must not compare equal to the
    // valid prefix before them.
    EXPECT_EQ(compare("", "\xff"), -1);
    EXPECT_EQ(compare("\xff", ""), 1);
    EXPECT_EQ(compare("a", "a\xff"), -1);
    EXPECT_EQ(compare("a\xff", "a"), 1);
    EXPECT_EQ(compare("a", "a\xc3"), -1);
    EXPECT_EQ(compare("a", "a\xe0\xac"), -1);
    EXPECT_EQ(compare("a", "a\xf0\x90\x80"), -1);
    EXPECT_EQ(compare("\xf0\x90\x80",
                      "\xf0\x90\x80"
                      "a"),
              -1);

    // Sequences with remaining length >= lead-byte length must not crash or
    // read out of bounds, and trailing valid characters compare
    // case-insensitively.
    EXPECT_EQ(compare("\xff"
                      "bcd",
                      "\xff"
                      "bce"),
              -1);
    EXPECT_EQ(compare("\xff"
                      "bce",
                      "\xff"
                      "bcd"),
              1);
    EXPECT_EQ(compare("\xff"
                      "BCD",
                      "\xff"
                      "bcd"),
              0);
    EXPECT_EQ(compare("\xc3"
                      "a",
                      "\xc3"
                      "b"),
              -1);
    EXPECT_EQ(compare("\xc3"
                      "A",
                      "\xc3"
                      "a"),
              0);

    // Maximal-subpart U+FFFD replacement semantics match ICU compareUTF8.
    EXPECT_EQ(compare("\xff", "\uFFFD"), 0);
    EXPECT_EQ(compare("\xff", "\xfe"), 0);
    EXPECT_EQ(compare("a\xff", "a\uFFFD"), 0);
    EXPECT_EQ(compare("a\xc3", "a\uFFFD"), 0);
    EXPECT_EQ(compare("\xf0\x90\x80", "\uFFFD"), 0);
    EXPECT_EQ(compare("\xf0\x90\x80"
                      "z",
                      "\uFFFD"
                      "z"),
              0);
    EXPECT_EQ(compare("\xed\xa0\x80", "\uFFFD\uFFFD\uFFFD"), 0);
    EXPECT_EQ(compare("\xc0\xaf", "\uFFFD\uFFFD"), 0);
    EXPECT_EQ(compare("\xf4\x90\x80\x80", "\uFFFD\uFFFD\uFFFD\uFFFD"), 0);

    // Embedded NUL bytes combined with ill-formed UTF-8.
    EXPECT_EQ(
        compare(absl::string_view("a\0", 2), absl::string_view("a\0\xff", 3)),
        -1);
    EXPECT_EQ(compare(absl::string_view("a\0\xff", 3),
                      absl::string_view("a\0\uFFFD", 5)),
              0);

    // ASCII ordering relative to replaced sequences.
    EXPECT_EQ(compare("a", "b"), -1);
    EXPECT_EQ(compare("b", "\xff"), -1);
    EXPECT_EQ(compare("a", "\xff"), -1);

    // Identical slices (valid and ill-formed) compare equal.
    const std::string invalid_slice =
        "\xff"
        "abc";
    EXPECT_EQ(compare(invalid_slice, invalid_slice), 0);
    const std::string ascii_slice = "AbCd";
    EXPECT_EQ(compare(ascii_slice, ascii_slice), 0);

    // Non-ASCII characters that fold to ASCII (U+212A Kelvin sign 'K' -> 'k'
    // in all modes; U+0130 'İ' -> 'i' in legacy UTF8CompareIgnoreCase, while
    // ICU secondary strength treats 'İ' as 'i' + combining dot above > 'i')
    // must not be bypassed by the ASCII fast path.
    EXPECT_EQ(compare("\u212A", "k"), 0);
    EXPECT_EQ(compare("k", "\u212A"), 0);
    EXPECT_EQ(compare("\u212A"
                      "a",
                      "KA"),
              0);
    if (mode == CollatorLegacyUnicodeMode::kLegacyIcuOnly) {
      EXPECT_EQ(compare("\u0130", "i"), 1);
      EXPECT_EQ(compare("i", "\u0130"), -1);
      EXPECT_EQ(compare("\u0130"
                        "A",
                        "ia"),
                1);
    } else {
      EXPECT_EQ(compare("\u0130", "i"), 0);
      EXPECT_EQ(compare("i", "\u0130"), 0);
      EXPECT_EQ(compare("\u0130"
                        "A",
                        "ia"),
                0);
    }

    // Early mismatch before an ill-formed suffix stops at the differing ASCII
    // prefix without error or mis-ordering.
    EXPECT_EQ(compare("a\xff"
                      "bcd",
                      "B\xff"
                      "abc"),
              -1);
    EXPECT_EQ(compare("B\xff"
                      "abc",
                      "a\xff"
                      "bcd"),
              1);
  }
}

TEST(CollatorInvalidUtf8Test, UnicodeCiPreservesStrictWeakOrdering) {
  const std::vector<CollatorLegacyUnicodeMode> modes = {
      CollatorLegacyUnicodeMode::kLegacyIcuOnly,
  };
  const std::vector<absl::string_view> inputs = {
      "",
      "a",
      "A",
      "b",
      "B",
      "i",
      "I",
      "\u0130",
      "k",
      "K",
      "\u212A",
      "z",
      "ä",
      "Ä",
      "a\xc3",
      "a\xff",
      "a\uFFFD",
      "\x80",
      "\xc0\xaf",
      "\xed\xa0\x80",
      "\xf0\x90\x80",
      "\xf4\x90\x80\x80",
      "\xfe",
      "\xff",
      "\uFFFD",
      "\xff"
      "bcd",
      "\xff"
      "BCD",
      "\xff"
      "bce",
  };

  for (CollatorLegacyUnicodeMode mode : modes) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const GoogleSqlCollator> collator,
                         MakeSqlCollator("unicode:ci", mode));
    const size_t n = inputs.size();
    std::vector<std::vector<int64_t>> matrix(n, std::vector<int64_t>(n));
    for (size_t i = 0; i < n; ++i) {
      for (size_t j = 0; j < n; ++j) {
        absl::Status status;
        matrix[i][j] = collator->CompareUtf8(inputs[i], inputs[j], &status);
        GOOGLESQL_ASSERT_OK(status);
        EXPECT_TRUE(matrix[i][j] == -1 || matrix[i][j] == 0 ||
                    matrix[i][j] == 1);
      }
    }
    for (size_t i = 0; i < n; ++i) {
      EXPECT_EQ(matrix[i][i], 0);
      for (size_t j = 0; j < n; ++j) {
        EXPECT_EQ(matrix[i][j], -matrix[j][i]);
        for (size_t k = 0; k < n; ++k) {
          if (matrix[i][j] < 0 && matrix[j][k] < 0) {
            EXPECT_LT(matrix[i][k], 0);
          }
          if (matrix[i][j] == 0 && matrix[j][k] == 0) {
            EXPECT_EQ(matrix[i][k], 0);
          }
        }
      }
    }
  }
}

}  // namespace googlesql

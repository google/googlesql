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

#include "googlesql/common/string_search.h"

#include <cstddef>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

using ::testing::ElementsAre;

constexpr size_t kNpos = absl::string_view::npos;
constexpr size_t kLong = kMaxShortNeedleSize + 1;

TEST(FindSubstringTest, Basic) {
  EXPECT_EQ(FindSubstring("abcabcab", "ab"), 0);
  EXPECT_EQ(FindSubstring("abcabcab", "ab", 1), 3);
  EXPECT_EQ(FindSubstring("abcabcab", "ab", 7), kNpos);
  EXPECT_EQ(FindSubstring("abcabcab", "abcd"), kNpos);
  EXPECT_EQ(FindSubstring("abc", ""), 0);
  EXPECT_EQ(FindSubstring("abc", "", 3), 3);
  EXPECT_EQ(FindSubstring("abc", "", 4), kNpos);
  EXPECT_EQ(FindSubstring("abc", "abc", kNpos), kNpos);
  EXPECT_EQ(FindSubstring("", ""), 0);
  EXPECT_EQ(FindSubstring(absl::string_view(), ""), 0);
  EXPECT_EQ(FindSubstring(absl::string_view(), "a"), kNpos);
  EXPECT_EQ(FindSubstring("ab", "abc"), kNpos);
  EXPECT_EQ(FindSubstring(absl::string_view("a\0b\0c", 5),
                          absl::string_view("\0c", 2)),
            3);
}

TEST(SubstringSearcherTest, ShortPeriod) {
  EXPECT_EQ(SubstringSearcher("abab").short_period(), 0);  // Short needle.
  EXPECT_EQ(SubstringSearcher(std::string(kLong, 'a')).short_period(), 1);
  std::string ab;
  while (ab.size() < kLong) absl::StrAppend(&ab, "ab");
  EXPECT_EQ(SubstringSearcher(ab).short_period(), 2);
  std::string abc = absl::StrCat(ab, "c");
  EXPECT_EQ(SubstringSearcher(abc).short_period(), 0);
  // Smallest period is more than half the size.
  EXPECT_EQ(SubstringSearcher(absl::StrCat(abc, ab)).short_period(), 0);
  EXPECT_EQ(SubstringSearcher(absl::StrCat(abc, abc)).short_period(),
            abc.size());
}

TEST(SubstringSearcherTest, NaiveSearchIsLinear) {
  EXPECT_TRUE(NaiveSearchIsLinear(kMaxShortNeedleSize, 1 << 30));
  EXPECT_FALSE(NaiveSearchIsLinear(kLong, 1 << 30));
  EXPECT_FALSE(NaiveSearchIsLinear(kLong, absl::string_view::npos));
  // Needle longer than the haystack, or nearly as long.
  EXPECT_TRUE(NaiveSearchIsLinear(1000, 999));
  EXPECT_TRUE(NaiveSearchIsLinear(1000, 1000));
  EXPECT_TRUE(NaiveSearchIsLinear(1000, 1100));
  EXPECT_FALSE(NaiveSearchIsLinear(1 << 20, 2 << 20));
}

TEST(SubstringSearcherTest, Reusable) {
  const std::string needle = absl::StrCat(std::string(kLong, 'a'), "b");
  const SubstringSearcher searcher(needle);
  EXPECT_EQ(searcher.Find(absl::StrCat("x", needle)), 1);
  EXPECT_EQ(searcher.Find(absl::StrCat("xy", needle)), 2);
  EXPECT_EQ(searcher.Find(absl::StrCat("xy", needle), 3), kNpos);
  EXPECT_EQ(searcher.Find(needle.substr(1)), kNpos);
}

// Parameterized by (text, delimiter).
class ByStringLinearTest
    : public ::testing::TestWithParam<
          std::tuple<absl::string_view, absl::string_view>> {};

TEST_P(ByStringLinearTest, MatchesByString) {
  const auto [text, delimiter] = GetParam();
  // The default parameter printer doesn't distinguish a null text from "".
  SCOPED_TRACE(absl::StrCat("null text: ", text.data() == nullptr));
  std::vector<absl::string_view> expected =
      absl::StrSplit(text, absl::ByString(delimiter));
  std::vector<absl::string_view> actual =
      absl::StrSplit(text, ByStringLinear(delimiter));
  EXPECT_EQ(actual, expected);
}

INSTANTIATE_TEST_SUITE_P(
    TextsAndDelimiters, ByStringLinearTest,
    ::testing::Combine(
        ::testing::Values(absl::string_view(), absl::string_view(""),
                          absl::string_view("a"), absl::string_view("a,b,,c,"),
                          absl::string_view(",,"),
                          absl::string_view("abcabcab")),
        ::testing::Values(absl::string_view(""), absl::string_view(","),
                          absl::string_view(",,"), absl::string_view("ab"),
                          absl::string_view("abcabcabc"))));

// Returns a random string of `size` bytes over a small alphabet, so that
// partial and overlapping matches are common.
std::string RandomString(std::mt19937& rng, size_t size, int alphabet_size) {
  std::uniform_int_distribution<int> dist(0, alphabet_size - 1);
  std::string result(size, ' ');
  for (char& c : result) {
    c = static_cast<char>('a' + dist(rng));
  }
  return result;
}

// Returns a random needle with `min_size` to `max_size` bytes, made by
// repeating a random string of 1 to `max_period` bytes. Needles are often
// periodic or nearly periodic.
std::string RandomNeedle(std::mt19937& rng, size_t min_size, size_t max_size,
                         size_t max_period) {
  const size_t size =
      std::uniform_int_distribution<size_t>(min_size, max_size)(rng);
  const std::string period = RandomString(
      rng, std::uniform_int_distribution<size_t>(1, max_period)(rng), 2);
  std::string needle;
  while (needle.size() < size) {
    absl::StrAppend(&needle, period);
  }
  needle.resize(size);
  if (std::bernoulli_distribution(0.3)(rng)) {
    needle[std::uniform_int_distribution<size_t>(0, size - 1)(rng)] = 'c';
  }
  return needle;
}

// Returns a random haystack that contains several (possibly overlapping)
// copies and partial copies of `needle`.
std::string RandomHaystack(std::mt19937& rng, absl::string_view needle) {
  std::string haystack;
  std::uniform_int_distribution<size_t> size_dist(0, needle.size());
  const int num_pieces = std::uniform_int_distribution<int>(0, 10)(rng);
  for (int i = 0; i < num_pieces; ++i) {
    switch (std::uniform_int_distribution<int>(0, 3)(rng)) {
      case 0:
      case 1:
        absl::StrAppend(&haystack, needle);
        break;
      case 2:
        absl::StrAppend(&haystack, needle.substr(0, size_dist(rng)));
        break;
      default:
        absl::StrAppend(&haystack, RandomString(rng, size_dist(rng), 2));
        break;
    }
  }
  return haystack;
}

// Compares against absl::string_view::find() and rfind(), with every start
// position and step size. Visiting every occurrence from every start position
// is quadratic in the haystack size, so for long haystacks only about
// `max_starts` evenly spaced start positions are used.
void CheckAgainstStringView(absl::string_view haystack,
                            absl::string_view needle,
                            size_t max_starts = kNpos) {
  SCOPED_TRACE(absl::StrCat("haystack: ", haystack, "\nneedle: ", needle));
  for (size_t pos = 0; pos <= haystack.size() + 1; ++pos) {
    ASSERT_EQ(FindSubstring(haystack, needle, pos), haystack.find(needle, pos))
        << "pos: " << pos;
  }
  const size_t start_stride =
      max_starts == kNpos ? 1 : haystack.size() / max_starts + 1;
  for (size_t step = 1; step <= 3; ++step) {
    for (size_t start = 0; start <= haystack.size() + 1;
         start += start_stride) {
      // Without and with a haystack size hint.
      for (const SubstringSearcher& searcher :
           {SubstringSearcher(needle),
            SubstringSearcher(needle, haystack.size())}) {
        SubstringOccurrenceFinder finder(haystack, searcher);
        for (size_t pos = start;;) {
          const size_t found = finder.Find(pos);
          ASSERT_EQ(found, haystack.find(needle, pos))
              << "start: " << start << " step: " << step << " pos: " << pos;
          if (found == kNpos) break;
          pos = found + step;
        }
      }
      ReverseSubstringOccurrenceFinder reverse_finder(haystack, needle);
      for (size_t pos = start;;) {
        const size_t found = reverse_finder.FindLast(pos);
        ASSERT_EQ(found, haystack.rfind(needle, pos))
            << "start: " << start << " step: " << step << " pos: " << pos;
        if (found == kNpos || found < step) break;
        pos = found - step;
      }
    }
  }
}

TEST(SubstringOccurrenceFinderTest, Examples) {
  const SubstringSearcher searcher("aa");
  SubstringOccurrenceFinder finder("aaaaa", searcher);
  EXPECT_EQ(finder.Find(0), 0);
  EXPECT_EQ(finder.Find(0), 0);
  EXPECT_EQ(finder.Find(1), 1);
  EXPECT_EQ(finder.Find(3), 3);
  EXPECT_EQ(finder.Find(4), kNpos);
  EXPECT_EQ(finder.Find(5), kNpos);

  ReverseSubstringOccurrenceFinder reverse_finder("aaaaa", "aa");
  EXPECT_EQ(reverse_finder.FindLast(kNpos), 3);
  EXPECT_EQ(reverse_finder.FindLast(2), 2);
  EXPECT_EQ(reverse_finder.FindLast(0), 0);
}

TEST(SubstringOccurrenceFinderTest, EmptyNeedle) {
  CheckAgainstStringView("", "");
  CheckAgainstStringView("abc", "");
}

struct RandomNeedleTestCase {
  std::string name;
  unsigned int seed;
  size_t min_needle_size = 1;
  size_t max_needle_size;
  // Maximum size of the repeated unit used to build the needle.
  size_t max_period = 5;
  int iterations;
  // See CheckAgainstStringView().
  size_t max_starts = kNpos;
};

class SubstringOccurrenceFinderRandomTest
    : public ::testing::TestWithParam<RandomNeedleTestCase> {};

TEST_P(SubstringOccurrenceFinderRandomTest, MatchesStringView) {
  const RandomNeedleTestCase& test_case = GetParam();
  std::mt19937 rng(test_case.seed);
  // Each iteration is a fresh random case; a separate test per iteration would
  // add thousands of tests without adding coverage.
  for (int iteration = 0; iteration < test_case.iterations; ++iteration) {
    const std::string needle =
        RandomNeedle(rng, test_case.min_needle_size, test_case.max_needle_size,
                     test_case.max_period);
    CheckAgainstStringView(RandomHaystack(rng, needle), needle,
                           test_case.max_starts);
  }
}

INSTANTIATE_TEST_SUITE_P(
    NeedleSizes, SubstringOccurrenceFinderRandomTest,
    ::testing::Values(
        RandomNeedleTestCase{.name = "ShortNeedles",
                             .seed = 12345,
                             .max_needle_size = 12,
                             .iterations = 3000},
        // Around kMaxShortNeedleSize, where the search switches to Two-Way.
        RandomNeedleTestCase{.name = "MediumNeedles",
                             .seed = 54321,
                             .max_needle_size = 2 * kLong,
                             .iterations = 300,
                             .max_starts = 20},
        // Longer than the 255-byte cap on `byte_shift_`, with periods both
        // shorter and longer than 255 bytes and than half the needle.
        RandomNeedleTestCase{.name = "LongNeedles",
                             .seed = 98765,
                             .min_needle_size = 256,
                             .max_needle_size = 1100,
                             .max_period = 600,
                             .iterations = 50,
                             .max_starts = 20}),
    [](const ::testing::TestParamInfo<RandomNeedleTestCase>& info) {
      return info.param.name;
    });

// Each of these takes minutes with a quadratic-time search, and causes the
// test to time out.
constexpr size_t kLargeSize = 4 << 20;

struct AdversarialNeedleTestCase {
  std::string name;
  // Builds the needle lazily, so that the multi-megabyte needles aren't
  // allocated at static initialization or printed as test parameters.
  std::string (*make_needle)();
};

class StringSearchAdversarialTest
    : public ::testing::TestWithParam<AdversarialNeedleTestCase> {};

TEST_P(StringSearchAdversarialTest, IsLinearTime) {
  const std::string haystack(kLargeSize, 'a');
  const std::string needle = GetParam().make_needle();
  EXPECT_EQ(FindSubstring(haystack, needle), kNpos);
  const SubstringSearcher searcher(needle);
  EXPECT_EQ(SubstringOccurrenceFinder(haystack, searcher).Find(0), kNpos);
  EXPECT_EQ(ReverseSubstringOccurrenceFinder(haystack, needle).FindLast(kNpos),
            kNpos);
  std::vector<absl::string_view> pieces =
      absl::StrSplit(haystack, ByStringLinear(needle));
  EXPECT_THAT(pieces, ElementsAre(haystack));
}

INSTANTIATE_TEST_SUITE_P(
    Needles, StringSearchAdversarialTest,
    ::testing::Values(
        // Every position is a candidate match that fails at the last byte.
        AdversarialNeedleTestCase{
            .name = "AThenB",
            .make_needle =
                [] {
                  return absl::StrCat(std::string(kLargeSize / 2 - 1, 'a'),
                                      "b");
                }},
        // Every position is a candidate match that fails at the first byte
        // when compared right to left.
        AdversarialNeedleTestCase{.name = "BThenA",
                                  .make_needle =
                                      [] {
                                        return absl::StrCat(
                                            "b", std::string(kLargeSize / 2 - 1,
                                                             'a'));
                                      }}),
    [](const ::testing::TestParamInfo<AdversarialNeedleTestCase>& info) {
      return info.param.name;
    });

// Visits every overlapping occurrence of `needle` in `haystack`, forward and
// backward.
void VisitAllOccurrences(absl::string_view haystack, absl::string_view needle,
                         size_t expected_count) {
  size_t count = 0;
  const SubstringSearcher searcher(needle);
  SubstringOccurrenceFinder finder(haystack, searcher);
  for (size_t pos = finder.Find(0); pos != kNpos; pos = finder.Find(pos + 1)) {
    ++count;
  }
  EXPECT_EQ(count, expected_count);

  count = 0;
  ReverseSubstringOccurrenceFinder reverse_finder(haystack, needle);
  for (size_t pos = reverse_finder.FindLast(kNpos); pos != kNpos;
       pos = pos == 0 ? kNpos : reverse_finder.FindLast(pos - 1)) {
    ++count;
  }
  EXPECT_EQ(count, expected_count);
}

TEST(StringSearchTest, ManyOverlappingOccurrencesAreLinearTime) {
  const std::string haystack(kLargeSize, 'a');
  // Period 1.
  const std::string a(kLargeSize / 2, 'a');
  VisitAllOccurrences(haystack, a, kLargeSize - a.size() + 1);
  // Period 2.
  std::string ab;
  while (ab.size() < kLargeSize) absl::StrAppend(&ab, "ab");
  VisitAllOccurrences(ab, absl::string_view(ab).substr(0, kLargeSize / 2),
                      kLargeSize / 4 + 1);
  // Smallest period larger than half the needle: occurrences overlap, but are
  // more than half a needle apart.
  const std::string needle = absl::StrCat(std::string(kLargeSize / 8, 'a'), "b",
                                          std::string(kLargeSize / 16, 'a'));
  std::string haystack2;
  while (haystack2.size() < kLargeSize) {
    absl::StrAppend(&haystack2, std::string(kLargeSize / 8, 'a'), "b");
  }
  VisitAllOccurrences(haystack2, needle, 7);
}

}  // namespace
}  // namespace googlesql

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

// Worst-case linear-time substring search.
//
// `absl::string_view::find()`, `absl::string_view::rfind()`, `absl::StrSplit()`
// with a string delimiter, and `absl::StrReplaceAll()` take
// O(haystack.size() * needle.size()) time in the worst case, e.g. for haystack
// "aaa...a" and needle "aa...ab". With user-controlled inputs of a few MB, a
// single call can take minutes of CPU without allocating memory. Functions that
// search for a user-provided substring should use the functions in this file.
//
// Long needles use the Two-Way algorithm (Crochemore and Perrin, "Two-way
// string-matching", JACM 38(3), 1991), which takes worst-case linear time and
// O(1) extra memory. Unlike Knuth-Morris-Pratt or `std::boyer_moore_searcher`,
// it does not allocate O(needle.size()) memory, which matters when the needle
// is a multi-MB user-provided value.
//
// glibc's and musl's `memmem()` use Two-Way, but LLVM libc's `memmem()` and
// `strstr()` use a quadratic-time naive search, so we can't rely on
// `memmem()`.

#ifndef GOOGLESQL_COMMON_STRING_SEARCH_H_
#define GOOGLESQL_COMMON_STRING_SEARCH_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "absl/base/attributes.h"
#include "absl/base/optimization.h"
#include "absl/strings/string_view.h"

namespace googlesql {

// Needles of at most this many bytes are searched with
// `absl::string_view::find()` (memchr() and memcmp()), which is usually faster
// than Two-Way for short needles, and whose worst case is bounded by
// haystack.size() * kMaxShortNeedleSize.
inline constexpr size_t kMaxShortNeedleSize = 64;

// Returns true if `absl::string_view::find()` of a needle of `needle_size`
// bytes in a haystack of `haystack_size` bytes takes worst-case linear time,
// i.e. at most about kMaxShortNeedleSize * (haystack_size + needle_size)
// byte comparisons. This holds for short needles, and for needles that are
// nearly as long as the haystack (so there are few candidate positions). In
// these cases, find() is faster than Two-Way, which needs O(needle_size)
// precomputation.
inline bool NaiveSearchIsLinear(size_t needle_size, size_t haystack_size) {
  return needle_size <= kMaxShortNeedleSize || needle_size > haystack_size ||
         haystack_size - needle_size + 1 <=
             kMaxShortNeedleSize * (haystack_size / needle_size + 1);
}

// Searches for a fixed needle in any number of haystacks. Construction takes
// O(needle.size()) time; each search takes worst-case
// O(haystack.size() - pos + needle.size()) time, and is often sublinear for
// long needles. The object uses no heap memory, and can be cached and shared by
// engines that search for the same needle many times (e.g. a constant argument
// of STRPOS or REPLACE), although construction is cheap compared to most
// searches.
//
// Does not copy `needle`, which must outlive this object.
class SubstringSearcher {
 public:
  explicit SubstringSearcher(
      absl::string_view needle ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : SubstringSearcher(needle, absl::string_view::npos) {}

  // Same, but `Find()` will only be called with haystacks of at most
  // `max_haystack_size` bytes. If `absl::string_view::find()` is linear-time
  // for all such haystacks (see NaiveSearchIsLinear()), this skips the
  // O(needle.size()) precomputation. Use this when building a searcher for a
  // single haystack, which is often shorter than or similar in size to the
  // needle.
  SubstringSearcher(absl::string_view needle ABSL_ATTRIBUTE_LIFETIME_BOUND,
                    size_t max_haystack_size);

  // Same as `haystack.find(needle, pos)`.
  size_t Find(absl::string_view haystack, size_t pos = 0) const {
    // Keep the inlined part minimal: short needles go straight to find().
    if (ABSL_PREDICT_TRUE(!precomputed_)) {
      return haystack.find(needle_, pos);
    }
    return FindLong(haystack, pos);
  }

  absl::string_view needle() const { return needle_; }

  // Returns the smallest period p of the needle (needle[i] == needle[i + p] for
  // all valid i), if p <= needle.size() / 2 and the Two-Way parameters were
  // precomputed. Otherwise returns 0.
  size_t short_period() const { return short_period_; }

 private:
  // Two-Way search, if precomputed_. Uses find() for haystacks where naive
  // search is linear.
  size_t FindLong(absl::string_view haystack, size_t pos) const;

  absl::string_view needle_;
  // True if the Two-Way parameters below were computed.
  bool precomputed_ = false;
  // Two-Way parameters, for long needles: needle_ = u v, where
  // u = needle_.substr(0, critical_pos_) is matched right to left after
  // v = needle_.substr(critical_pos_) is matched left to right. After a
  // mismatch in u, or a match, the search window moves by `shift_`.
  size_t critical_pos_ = 0;
  size_t shift_ = 0;
  // If true, `shift_` is the period of `needle_`, and after a shift, the first
  // needle_.size() - shift_ bytes of the window are known to match.
  bool periodic_ = false;
  size_t short_period_ = 0;
  // For long needles, the distance from the last occurrence of each byte value
  // in `needle_` to the end of `needle_` (or needle_.size() if absent), capped
  // at 255. Used to skip windows whose last byte cannot match. Left
  // uninitialized unless `precomputed_`, to make construction cheap. (Copying
  // indeterminate unsigned char values is well-defined.)
  std::array<uint8_t, 256> byte_shift_;
};

// Same as `haystack.find(needle, pos)`, but in worst-case
// O(haystack.size() - pos + needle.size()) time.
inline size_t FindSubstring(absl::string_view haystack,
                            absl::string_view needle, size_t pos = 0) {
  if (pos > haystack.size() ||
      NaiveSearchIsLinear(needle.size(), haystack.size() - pos)) {
    return haystack.find(needle, pos);
  }
  return SubstringSearcher(needle).Find(haystack, pos);
}

// A delimiter for `absl::StrSplit()` that is equivalent to `absl::ByString`,
// but takes worst-case linear time. For example:
//
//   std::vector<absl::string_view> pieces =
//       absl::StrSplit(text, ByStringLinear(delimiter));
//
// Does not copy `delimiter`, which must outlive this object.
class ByStringLinear {
 public:
  explicit ByStringLinear(
      absl::string_view delimiter ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : searcher_(delimiter) {}
  // Only splits texts of at most `max_text_size` bytes. See SubstringSearcher.
  ByStringLinear(absl::string_view delimiter ABSL_ATTRIBUTE_LIFETIME_BOUND,
                 size_t max_text_size)
      : searcher_(delimiter, max_text_size) {}
  explicit ByStringLinear(const SubstringSearcher& delimiter)
      : searcher_(delimiter) {}
  absl::string_view Find(absl::string_view text ABSL_ATTRIBUTE_LIFETIME_BOUND,
                         size_t pos) const;

 private:
  SubstringSearcher searcher_;
};

// Finds successive, possibly overlapping, occurrences of `needle` in
// `haystack`, in increasing order of position. The total time for any
// sequence of calls to `Find()` is worst-case
// O(haystack.size() + needle.size()), rather than
// O(haystack.size() * needle.size()) for the equivalent calls to
// `absl::string_view::find()`.
//
// Does not copy `haystack` or `searcher`, which must outlive this object.
class SubstringOccurrenceFinder {
 public:
  SubstringOccurrenceFinder(
      absl::string_view haystack ABSL_ATTRIBUTE_LIFETIME_BOUND,
      const SubstringSearcher& searcher ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : haystack_(haystack), searcher_(searcher) {}

  // Same as `haystack.find(needle, pos)`. `pos` must not be smaller than in the
  // previous call.
  size_t Find(size_t pos);

 private:
  const absl::string_view haystack_;
  const SubstringSearcher& searcher_;
  // The result of the previous call to `Find()`, or npos if there was none.
  size_t last_match_ = absl::string_view::npos;
  // True if a previous call to `Find()` returned npos.
  bool exhausted_ = false;
};

// Finds successive, possibly overlapping, occurrences of `needle` in
// `haystack`, in decreasing order of position. The total time for any
// sequence of calls to `FindLast()` is worst-case
// O(haystack.size() + needle.size()).
//
// For needles of more than `kMaxShortNeedleSize` bytes, the first call to
// `FindLast()` copies and reverses `needle` and the part of `haystack` that it
// searches.
//
// Does not copy `haystack` or `needle`, which must outlive this object.
class ReverseSubstringOccurrenceFinder {
 public:
  ReverseSubstringOccurrenceFinder(
      absl::string_view haystack ABSL_ATTRIBUTE_LIFETIME_BOUND,
      absl::string_view needle ABSL_ATTRIBUTE_LIFETIME_BOUND);
  ReverseSubstringOccurrenceFinder(const ReverseSubstringOccurrenceFinder&) =
      delete;
  ReverseSubstringOccurrenceFinder& operator=(
      const ReverseSubstringOccurrenceFinder&) = delete;
  ~ReverseSubstringOccurrenceFinder();

  // Same as `haystack.rfind(needle, pos)`. `pos` must not be larger than in
  // the previous call.
  size_t FindLast(size_t pos);

 private:
  const absl::string_view haystack_;
  const absl::string_view needle_;
  // For long needles, the prefix of `haystack_` that can contain matches (as
  // determined by the first call to `FindLast()`), reversed, and `needle_`
  // reversed.
  std::string reversed_haystack_;
  std::string reversed_needle_;
  std::optional<SubstringSearcher> reversed_searcher_;
  // The largest possible match position in `haystack_`, which corresponds to
  // position 0 in `reversed_haystack_`.
  size_t reversed_max_start_ = 0;
  // Searches `reversed_haystack_`, once it is initialized.
  std::optional<SubstringOccurrenceFinder> reversed_finder_;
};

}  // namespace googlesql

#endif  // GOOGLESQL_COMMON_STRING_SEARCH_H_

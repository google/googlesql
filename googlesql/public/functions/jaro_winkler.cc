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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "unicode/umachine.h"
#include "unicode/utf8.h"

namespace googlesql {
namespace functions {
namespace {

// The longest inputs that FindMatches() scans, in bytes / code points. See
// FindMatches() for the reasons.
//
// In microbenchmarks comparing random letters (built with -c opt), scanning is
// fastest for unrelated inputs up to 10 bytes or 16 code points, and for
// similar inputs up to 12 bytes or 40 code points. These limits are the largest
// tested sizes at which scanning wins for an even mix of both. The code-point
// limit is higher because queues take longer to prepare than cursors.
constexpr size_t kMaxBytesForScan = 10;
constexpr size_t kMaxCodePointsForScan = 24;

// The Jaro measure matches the items of two sequences `t1` and `t2` as
// follows: going through `t1` in order, the item at position i1 is matched
// with the first item of `t2` that is equal to it, is at most `search_range`
// positions away from i1, and is not matched yet.
//
// The three functions below find these matches in different ways. They find
// the same matches, and differ in the time and the memory that they need.
// FindMatches() chooses between them.
//
// Each of them sets `matched1[i]` / `matched2[i]` to true for the matched
// positions of `t1` / `t2`, and returns the number of matches. `t1` and `t2`
// must not be empty and must have at most internal::kJaroWinklerMaxInputSize
// items, because positions are stored in 32 bits; the entry points check this
// with ValidateInputSizes(). `matched1` / `matched2` must have the size of
// `t1` / `t2` and must be all false.

// Finds the matches by scanning: for every item of `t1`, it goes through the
// search range in `t2`.
//
// This needs no preparation and no extra memory, but it takes
// O(|t1| * search_range) time, which is quadratic in the size of the inputs.
template <class T>
size_t FindMatchesByScan(const T& t1, const T& t2, size_t search_range,
                         std::vector<bool>& matched1,
                         std::vector<bool>& matched2) {
  size_t matches = 0;
  for (size_t i1 = 0; i1 < t1.size(); ++i1) {
    const size_t lo2 = i1 > search_range ? i1 - search_range : 0;
    const size_t hi2 = std::min(i1 + search_range, t2.size() - 1);
    for (size_t i2 = lo2; i2 <= hi2; ++i2) {
      if (!matched2[i2] && t1[i1] == t2[i2]) {
        matched1[i1] = true;
        matched2[i2] = true;
        ++matches;
        break;
      }
    }
  }
  return matches;
}

// Finds the matches of two byte sequences with cursors: for every byte value,
// it remembers where the search in `t2` has to resume.
//
// This works because equal bytes of `t2` are matched from left to right, and
// the search range only moves forward while i1 grows. So once the search for a
// byte value has gone past a position of `t2`, no later search for the same
// value can match that position.
//
// All searches for one byte value together go through `t2` at most once, which
// makes at most 256 passes over `t2`. This takes O(|t1| + |t2|) time, and no
// memory apart from the 256 cursors.
size_t FindMatchesWithCursors(absl::string_view t1, absl::string_view t2,
                              size_t search_range, std::vector<bool>& matched1,
                              std::vector<bool>& matched2) {
  // cursors[b] is the first position of `t2` that can still be matched with
  // the byte value b: every earlier position that holds b is either matched
  // or behind the search range for good.
  std::array<uint32_t, 256> cursors = {};
  size_t matches = 0;
  for (size_t i1 = 0; i1 < t1.size(); ++i1) {
    const size_t lo2 = i1 > search_range ? i1 - search_range : 0;
    const size_t hi2 = std::min(i1 + search_range, t2.size() - 1);
    uint32_t& cursor = cursors[static_cast<uint8_t>(t1[i1])];
    const size_t from = std::max<size_t>(cursor, lo2);
    if (from > hi2) continue;
    const void* found = std::memchr(t2.data() + from, t1[i1], hi2 - from + 1);
    if (found == nullptr) {
      cursor = static_cast<uint32_t>(hi2 + 1);
      continue;
    }
    const size_t i2 = static_cast<const char*>(found) - t2.data();
    matched1[i1] = true;
    matched2[i2] = true;
    ++matches;
    cursor = static_cast<uint32_t>(i2 + 1);
  }
  return matches;
}

// Finds the matches of two sequences of code points with queues: for every
// code point of the shorter input, it keeps the positions that hold this code
// point and can still be matched, in increasing order.
//
// This works for the same reason as cursors do. A match takes the front of a
// queue, and a position that falls behind the search range leaves its queue
// for good, so every position of the indexed input is handled once.
//
// This takes O(|t1| + |t2|) expected time. It needs a hash map with an entry
// for every distinct code point of the shorter input, and 4 bytes per code
// point of the shorter input.
size_t FindMatchesWithQueues(const std::vector<char32_t>& t1,
                             const std::vector<char32_t>& t2,
                             size_t search_range, std::vector<bool>& matched1,
                             std::vector<bool>& matched2) {
  // Index the shorter sequence so `next_in_queue` and `queue_front` scale with
  // min(|t1|, |t2|). Swapping the inputs gives the same matches: for one code
  // point, matching from either side merges its sorted positions in `t1` and
  // `t2`. The two front positions match if they are at most `search_range`
  // apart; otherwise the smaller one is too far from all remaining positions
  // of the other input and is dropped.
  if (t1.size() < t2.size()) {
    return FindMatchesWithQueues(t2, t1, search_range, matched2, matched1);
  }
  // queue_front maps a code point to the front of its queue, next_in_queue[i2]
  // is the position that follows i2 in its queue, and end_of_queue marks the
  // end of a queue.
  const uint32_t end_of_queue = static_cast<uint32_t>(t2.size());
  std::vector<uint32_t> next_in_queue(t2.size());
  absl::flat_hash_map<char32_t, uint32_t> queue_front;
  for (size_t i2 = t2.size(); i2-- > 0;) {
    uint32_t& front =
        queue_front.try_emplace(t2[i2], end_of_queue).first->second;
    next_in_queue[i2] = front;
    front = static_cast<uint32_t>(i2);
  }
  size_t matches = 0;
  // Positions of `t1` at or beyond `t2.size() + search_range` have
  // `lo2 >= t2.size()`, so no position in `t2` can be within `search_range`.
  const size_t max_i1 = std::min(t1.size(), t2.size() + search_range);
  for (size_t i1 = 0; i1 < max_i1; ++i1) {
    auto queue = queue_front.find(t1[i1]);
    if (queue == queue_front.end()) continue;
    const size_t lo2 = i1 > search_range ? i1 - search_range : 0;
    const size_t hi2 = std::min(i1 + search_range, t2.size() - 1);
    uint32_t i2 = queue->second;
    while (i2 != end_of_queue && i2 < lo2) i2 = next_in_queue[i2];
    if (i2 != end_of_queue && i2 <= hi2) {
      matched1[i1] = true;
      matched2[i2] = true;
      ++matches;
      i2 = next_in_queue[i2];
      if (matches == t2.size()) break;
    }
    queue->second = i2;
  }
  return matches;
}

// Finds the matching items of `t1` and `t2`, and chooses how to find them by
// the kind and the size of the inputs. The comment above FindMatchesByScan()
// describes the arguments and the result. T must be absl::string_view, for
// bytes, or std::vector<char32_t>, for code points.
template <class T>
size_t FindMatches(const T& t1, const T& t2, size_t search_range,
                   std::vector<bool>& matched1, std::vector<bool>& matched2) {
  constexpr bool kItemsAreBytes = std::is_same_v<T, absl::string_view>;
  const size_t max_size_for_scan =
      kItemsAreBytes ? kMaxBytesForScan : kMaxCodePointsForScan;
  if (std::max(t1.size(), t2.size()) <= max_size_for_scan) {
    // Short inputs, like most names and words. Scanning them takes only a few
    // steps, which is faster than preparing 256 cursors or a hash map.
    return FindMatchesByScan(t1, t2, search_range, matched1, matched2);
  } else if constexpr (kItemsAreBytes) {
    // Longer byte sequences. Scanning them takes quadratic time, which would
    // be minutes for inputs of 1 MB. Cursors take linear time. Unlike queues,
    // they need neither a hash map nor memory in proportion to the inputs.
    return FindMatchesWithCursors(t1, t2, search_range, matched1, matched2);
  } else {
    // Longer sequences of code points. Scanning them takes quadratic time,
    // and so can cursors: they go through `t2` once for every distinct value,
    // and all code points of an input can be distinct. Queues take linear
    // time.
    return FindMatchesWithQueues(t1, t2, search_range, matched1, matched2);
  }
}

// Implementation of the Jaro-Winkler string similarity measure.
//
// Jaro-Winkler is a fuzzy/approximate string matching measure:
// comparing identical strings gives 1.0, comparing completely
// dissimilar strings gives 0.0.  First, the "Jaro counting" counts the
// number of matching items within a band and the number of transposed
// items, and forms a measure out of those, normalized by the string
// lengths.  Second, if the Jaro measure is high enough (default: 0.7 or
// higher), the Winkler correction boosts the measure for strings that
// match well at their beginnings (at most 4 characters, by default).
//
// Note that even as we speak here of "strings" and characters, the
// JaroWinkler class is a template over the sequence type. See below for
// the requirements and for the sequence types that it supports.
//
// Sample usage:
//
// JaroWinkler<absl::string_view> jw;
// double sim = jw.Similarity("alf", "alfred");
//
// Links:
// https://en.wikipedia.org/wiki/Jaro-Winkler_distance
// https://www.census.gov/geo/msb/stand/strcmp.c
//
// Note that this implementation by design does not do any sort of
// "normalization" or "canonicalization" of the inputs, such as
// lowercasing, or Unicode compose/decompose/normalization.  Anything
// like that (probably including caching) is expected to be handled by
// whoever is using the templated JaroWinkler class.
struct JaroWinklerParam {
  JaroWinklerParam()
      : prefix_correction_threshold(0.7),
        prefix_correction_max_size(4),
        prefix_scaling_factor(0.1) {}
  // Jaro similarities lower than this threshold do not get
  // the Winkler prefix correction added to them.
  double prefix_correction_threshold;
  // For the Winkler prefix correction, consider at most this many
  // items from the beginning.
  int32_t prefix_correction_max_size;
  // The scaling factor for the prefix correction.
  double prefix_scaling_factor;
};

// The class/type T needs to support the following methods/operators:
// t.empty()
// t.size()
// t[i]
// and the t[i] need to support the == and != operators.
// FindMatches() needs to support T, too: it accepts absl::string_view and
// std::vector<char32_t>.
template <class T>
class JaroWinkler {
 public:
  explicit JaroWinkler(const JaroWinklerParam& param) : param_(param) {}

  JaroWinkler() : param_(DefaultParam()) {}

  static const JaroWinklerParam& DefaultParam() {
    static const JaroWinklerParam kJaroWinklerDefaultParam;
    return kJaroWinklerDefaultParam;
  }

  // JaroSimilarity() is the similarity [0.0, 1.0] between the strings
  // given the numbers of matching and transposed characters.  Usually
  // you will want to use the Similarity() method instead, which is
  // Jaro similarity with the Winkler prefix correction.
  double JaroSimilarity(const T& t1, const T& t2) const {
    // Sanity check: if one vector is empty, no match,
    // except that if both are empty, match.
    if (t1.empty()) {
      return t2.empty() ? 1.0 : 0.0;
    } else if (t2.empty()) {
      return 0.0;
    }

    JaroCounts counts = JaroCount(t1, t2);

    if (counts.matches == 0) return 0.0;

    return (counts.matches / static_cast<double>(t1.size()) +
            counts.matches / static_cast<double>(t2.size()) +
            (counts.matches - counts.transposes) /
                static_cast<double>(counts.matches)) /
           3.0;
  }

  // Similarity is JaroDistance with the Winkler prefix correction.
  double Similarity(const T& t1, const T& t2) const {
    double sim = JaroSimilarity(t1, t2);
    if (sim <= param_.prefix_correction_threshold) return sim;
    return sim + WinklerPrefixCorrection(t1, t2, sim);
  }

  // Distance is simply 1.0 - Similarity.
  double Distance(const T& t1, const T& t2) const {
    return 1.0 - Similarity(t1, t2);
  }

  // In case one needs to inspect the parameters.
  // (One can set them only in constructor time.)
  const JaroWinklerParam& param() const { return param_; }

 private:
  struct JaroCounts {
    size_t matches = 0;
    size_t transposes = 0;
  };

  JaroCounts JaroCount(const T& t1, const T& t2) const {
    JaroCounts counts;

    // Get the width of the band inside which we will look for matches
    // and transposes.  The width of the band is half of the length of
    // the longer string, minus one, but at least zero.
    size_t max_size = std::max(t1.size(), t2.size());
    size_t search_range = max_size < 2 ? 0 : max_size / 2 - 1;

    // We need to record which at positions we have matched.
    std::vector<bool> m1(t1.size(), false);
    std::vector<bool> m2(t2.size(), false);

    // First count the matches.
    counts.matches = FindMatches(t1, t2, search_range, m1, m2);

    if (counts.matches == 0) return counts;

    // Then count the transposes.  We first count "half-transposes",
    // and then divide by two.
    size_t i2 = 0;
    for (size_t i1 = 0; i1 < t1.size(); i1++) {
      if (m1[i1]) {
        size_t i3;
        for (i3 = i2; i3 < t2.size(); i3++) {
          if (m2[i3]) {
            i2 = i3 + 1;
            break;
          }
        }
        if (t1[i1] != t2[i3]) {
          counts.transposes++;
        }
      }
    }

    counts.transposes /= 2;
    return counts;
  }

  double WinklerPrefixCorrection(const T& t1, const T& t2,
                                 double jaro_similarity) const {
    size_t limit = std::min<size_t>(param_.prefix_correction_max_size,
                                    std::min(t1.size(), t2.size()));
    size_t prefix_size = 0;
    for (size_t i = 0; i < limit; i++) {
      if (t1[i] == t2[i]) {
        prefix_size++;
      } else {
        break;
      }
    }
    return prefix_size ? param_.prefix_scaling_factor * prefix_size *
                             (1.0 - jaro_similarity)
                       : 0.0;
  }

  JaroWinklerParam param_;  // Our parameters.
};

absl::Status ValidateJaroWinklerParams(
    std::optional<double> prefix_scaling_factor,
    std::optional<double> prefix_boost_threshold) {
  if (prefix_scaling_factor.has_value()) {
    double factor = *prefix_scaling_factor;
    if (std::isnan(factor) || factor < 0.0 || factor > 0.25) {
      return absl::OutOfRangeError(
          "The prefix_scaling_factor must be in [0, 0.25] range");
    }
  }
  if (prefix_boost_threshold.has_value()) {
    double threshold = *prefix_boost_threshold;
    if (std::isnan(threshold) || threshold < 0.0 || threshold > 1.0) {
      return absl::OutOfRangeError(
          "The prefix_boost_threshold must be in [0, 1] range");
    }
  }
  return absl::OkStatus();
}

// Returns an error if `s0` or `s1` is longer than `max_input_size` (clamped to
// internal::kJaroWinklerMaxInputSize).
absl::Status ValidateInputSizes(absl::string_view s0, absl::string_view s1,
                                size_t max_input_size) {
  const size_t effective_max_size =
      std::min(max_input_size, internal::kJaroWinklerMaxInputSize);
  if (s0.size() > effective_max_size || s1.size() > effective_max_size) {
    return absl::OutOfRangeError(absl::StrCat("The input size must be at most ",
                                              effective_max_size, " bytes"));
  }
  return absl::OkStatus();
}

// Returns true if `s` contains only ASCII characters.
bool IsAscii(absl::string_view s) {
  return absl::c_all_of(s, absl::ascii_isascii);
}

absl::StatusOr<std::vector<char32_t>> GetUtf8CodePoints(absl::string_view s) {
  std::vector<char32_t> result;
  // Every code point starts with a byte that is not a trail byte. This makes
  // the count below exact for well-formed UTF-8, and never too small.
  result.reserve(absl::c_count_if(s, [](char c) { return !U8_IS_TRAIL(c); }));
  int32_t offset = 0;
  while (offset < s.size()) {
    UChar32 character;
    U8_NEXT(s, offset, s.size(), character);
    if (character < 0) {
      return absl::OutOfRangeError("Invalid UTF8 string");
    }
    result.push_back(character);
  }

  return result;
}

}  // namespace

namespace internal {

absl::StatusOr<double> JaroWinklerSimilarityWithMaxInputSize(
    absl::string_view s0, absl::string_view s1,
    std::optional<double> prefix_scaling_factor,
    std::optional<double> prefix_boost_threshold, size_t max_input_size) {
  GOOGLESQL_RETURN_IF_ERROR(
      ValidateJaroWinklerParams(prefix_scaling_factor, prefix_boost_threshold));
  GOOGLESQL_RETURN_IF_ERROR(ValidateInputSizes(s0, s1, max_input_size));

  JaroWinklerParam param;
  if (prefix_scaling_factor.has_value()) {
    param.prefix_scaling_factor = *prefix_scaling_factor;
  }
  if (prefix_boost_threshold.has_value()) {
    param.prefix_correction_threshold = *prefix_boost_threshold;
  }
  if (IsAscii(s0) && IsAscii(s1)) {
    // ASCII strings are valid UTF-8 with one byte per code point, so comparing
    // their bytes gives the same result as comparing their code points. This
    // saves decoding the strings. For long strings, it also lets FindMatches()
    // use cursors instead of queues.
    JaroWinkler<absl::string_view> jw(param);
    return jw.Similarity(s0, s1);
  }
  GOOGLESQL_ASSIGN_OR_RETURN(std::vector<char32_t> code_points0, GetUtf8CodePoints(s0));
  GOOGLESQL_ASSIGN_OR_RETURN(std::vector<char32_t> code_points1, GetUtf8CodePoints(s1));
  JaroWinkler<std::vector<char32_t>> jw(param);
  return jw.Similarity(code_points0, code_points1);
}

absl::StatusOr<double> JaroWinklerSimilarityBytesWithMaxInputSize(
    absl::string_view s0, absl::string_view s1,
    std::optional<double> prefix_scaling_factor,
    std::optional<double> prefix_boost_threshold, size_t max_input_size) {
  GOOGLESQL_RETURN_IF_ERROR(
      ValidateJaroWinklerParams(prefix_scaling_factor, prefix_boost_threshold));
  GOOGLESQL_RETURN_IF_ERROR(ValidateInputSizes(s0, s1, max_input_size));
  JaroWinklerParam param;
  if (prefix_scaling_factor.has_value()) {
    param.prefix_scaling_factor = *prefix_scaling_factor;
  }
  if (prefix_boost_threshold.has_value()) {
    param.prefix_correction_threshold = *prefix_boost_threshold;
  }
  JaroWinkler<absl::string_view> jw(param);
  return jw.Similarity(s0, s1);
}

}  // namespace internal

absl::StatusOr<double> JaroWinklerSimilarity(
    absl::string_view s0, absl::string_view s1,
    std::optional<double> prefix_scaling_factor,
    std::optional<double> prefix_boost_threshold) {
  return internal::JaroWinklerSimilarityWithMaxInputSize(
      s0, s1, prefix_scaling_factor, prefix_boost_threshold,
      internal::kJaroWinklerMaxInputSize);
}

absl::StatusOr<double> JaroWinklerSimilarityBytes(
    absl::string_view s0, absl::string_view s1,
    std::optional<double> prefix_scaling_factor,
    std::optional<double> prefix_boost_threshold) {
  return internal::JaroWinklerSimilarityBytesWithMaxInputSize(
      s0, s1, prefix_scaling_factor, prefix_boost_threshold,
      internal::kJaroWinklerMaxInputSize);
}

}  // namespace functions
}  // namespace googlesql

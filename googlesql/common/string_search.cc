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

#include <string.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "googlesql/base/check.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

constexpr size_t kNpos = absl::string_view::npos;

// Computes the maximal suffix of `needle` under the byte order given by
// `less`. Returns the index of the byte before the start of that suffix (in
// [-1, size - 1)), and sets `*period` to the period of the suffix.
template <typename Less>
ptrdiff_t MaximalSuffix(absl::string_view needle, Less less,
                        ptrdiff_t* period) {
  const ptrdiff_t m = static_cast<ptrdiff_t>(needle.size());
  ptrdiff_t ms = -1;  // Index before the start of the current maximal suffix.
  ptrdiff_t j = 0;    // Start of the candidate suffix being compared, minus 1.
  ptrdiff_t k = 1;    // Offset within the current comparison.
  ptrdiff_t p = 1;    // Period of the current maximal suffix.
  while (j + k < m) {
    const unsigned char a = needle[j + k];
    const unsigned char b = needle[ms + k];
    if (less(a, b)) {
      // The candidate suffix is smaller; skip past it.
      j += k;
      k = 1;
      p = j - ms;
    } else if (a == b) {
      if (k != p) {
        ++k;
      } else {
        j += p;
        k = 1;
      }
    } else {
      // The candidate suffix is larger; it becomes the maximal suffix.
      ms = j;
      j = ms + 1;
      k = 1;
      p = 1;
    }
  }
  *period = p;
  return ms;
}

}  // namespace

SubstringSearcher::SubstringSearcher(absl::string_view needle,
                                     size_t max_haystack_size)
    : needle_(needle) {
  const size_t m = needle.size();
  if (NaiveSearchIsLinear(m, max_haystack_size)) {
    return;
  }
  precomputed_ = true;
  // Critical factorization: the larger of the two maximal suffixes (under
  // opposite orders) starts at a critical position.
  ptrdiff_t p, q;
  const ptrdiff_t i1 = MaximalSuffix(
      needle, [](unsigned char a, unsigned char b) { return a < b; }, &p);
  const ptrdiff_t i2 = MaximalSuffix(
      needle, [](unsigned char a, unsigned char b) { return a > b; }, &q);
  critical_pos_ = static_cast<size_t>(std::max(i1, i2) + 1);
  const size_t period = static_cast<size_t>(i1 > i2 ? p : q);
  if (memcmp(needle.data(), needle.data() + period, critical_pos_) == 0) {
    // needle[critical_pos_, m) has period `period`, and so does the whole
    // needle. This is its smallest period, since any period of the needle is a
    // period of the suffix.
    periodic_ = true;
    shift_ = period;
    short_period_ = period <= m / 2 ? period : 0;
  } else {
    // The smallest period of the needle is larger than
    // max(critical_pos_, m - critical_pos_). Use a shift that is safe for both
    // parts.
    shift_ = std::max(critical_pos_, m - critical_pos_) + 1;
  }
  // A smaller shift is always safe, so shifts are capped to fit in uint8_t.
  const size_t max_shift = std::numeric_limits<uint8_t>::max();
  byte_shift_.fill(static_cast<uint8_t>(std::min(m, max_shift)));
  for (size_t i = 0; i < m; ++i) {
    byte_shift_[static_cast<unsigned char>(needle[i])] =
        static_cast<uint8_t>(std::min(m - i - 1, max_shift));
  }
}

// This follows two_way_long_needle() in glibc's str-two-way.h. Before each
// Two-Way step, the last byte of the window is checked against `byte_shift_`
// (as in Boyer-Moore-Horspool), which allows skipping most windows in typical
// inputs without affecting the linear worst case.
size_t SubstringSearcher::FindLong(absl::string_view haystack,
                                   size_t pos) const {
  const size_t m = needle_.size();
  if (pos > haystack.size() || m > haystack.size() - pos) {
    return kNpos;
  }
  if (NaiveSearchIsLinear(m, haystack.size() - pos)) {
    return haystack.find(needle_, pos);
  }
  const unsigned char* const x =
      reinterpret_cast<const unsigned char*>(needle_.data());
  // Search in haystack[pos, end), and add `pos` to the result.
  const unsigned char* const y =
      reinterpret_cast<const unsigned char*>(haystack.data()) + pos;
  const size_t last_window = haystack.size() - pos - m;
  const size_t c = critical_pos_;
  if (periodic_) {
    // After a match of the right part, the first `memory` bytes of the next
    // window are known to match.
    size_t memory = 0;
    for (size_t j = 0; j <= last_window;) {
      size_t skip = byte_shift_[y[j + m - 1]];
      if (skip > 0) {
        if (memory > 0 && skip < shift_) {
          // The needle is periodic, but the last period of the window has a
          // byte out of place, so there can be no match until after it.
          skip = m - shift_;
        }
        memory = 0;
        j += skip;
        continue;
      }
      // The last byte is known to match.
      size_t i = std::max(c, memory);
      while (i < m - 1 && x[i] == y[i + j]) ++i;
      if (i < m - 1) {
        j += i - c + 1;
        memory = 0;
        continue;
      }
      i = c;
      while (i > memory && x[i - 1] == y[i - 1 + j]) --i;
      if (i <= memory) return pos + j;
      j += shift_;
      memory = m - shift_;
    }
  } else {
    for (size_t j = 0; j <= last_window;) {
      const size_t skip = byte_shift_[y[j + m - 1]];
      if (skip > 0) {
        j += skip;
        continue;
      }
      // The last byte is known to match.
      size_t i = c;
      while (i < m - 1 && x[i] == y[i + j]) ++i;
      if (i < m - 1) {
        j += i - c + 1;
        continue;
      }
      i = c;
      while (i > 0 && x[i - 1] == y[i - 1 + j]) --i;
      if (i == 0) return pos + j;
      j += shift_;
    }
  }
  return kNpos;
}

absl::string_view ByStringLinear::Find(absl::string_view text,
                                       size_t pos) const {
  // Same as absl::ByString.
  if (searcher_.needle().empty() && !text.empty()) {
    return text.substr(pos + 1, 0);
  }
  const size_t found = searcher_.Find(text, pos);
  if (found == kNpos) {
    return text.substr(text.size(), 0);
  }
  return text.substr(found, searcher_.needle().size());
}

// Complexity: Let m = needle.size() and n = haystack_.size(). Short needles
// take O(n * kMaxShortNeedleSize) time in total. For long needles:
//
// If the needle has a smallest period p <= m / 2 (short_period() > 0): after a
// match at i, there is no match in (i, i + p), and a match at i + p is detected
// by comparing p bytes. If there is no match at i + p, then there is no match
// in (i, i + m - p] (any match at i < j <= i + m - p would imply a period j - i
// that is a multiple of p, and so a match at i + p), so the next search starts
// at or after i + m - p + 1 >= i + m / 2 + 1. So there are O(n / m) searches,
// each taking time linear in the scanned range plus m.
//
// Otherwise, successive matches are more than m / 2 apart, so again there are
// O(n / m) searches.
size_t SubstringOccurrenceFinder::Find(size_t pos) {
  if (exhausted_) {
    return kNpos;
  }
  if (last_match_ != kNpos) {
    // `last_match_` is the first match at or after the previous `pos`.
    if (pos <= last_match_) {
      return last_match_;
    }
    const size_t p = searcher_.short_period();
    if (p > 0) {
      const size_t m = searcher_.needle().size();
      while (true) {
        // Check for a match at last_match_ + p. The first m - p bytes are
        // known to match.
        if (last_match_ + m + p > haystack_.size() ||
            haystack_.substr(last_match_ + m, p) !=
                searcher_.needle().substr(m - p)) {
          pos = std::max(pos, last_match_ + m - p + 1);
          break;
        }
        last_match_ += p;
        if (last_match_ >= pos) {
          return last_match_;
        }
      }
    }
  }
  last_match_ = searcher_.Find(haystack_, pos);
  exhausted_ = (last_match_ == kNpos);
  return last_match_;
}

ReverseSubstringOccurrenceFinder::ReverseSubstringOccurrenceFinder(
    absl::string_view haystack, absl::string_view needle)
    : haystack_(haystack), needle_(needle) {}

ReverseSubstringOccurrenceFinder::~ReverseSubstringOccurrenceFinder() = default;

size_t ReverseSubstringOccurrenceFinder::FindLast(size_t pos) {
  if (needle_.size() <= kMaxShortNeedleSize) {
    return haystack_.rfind(needle_, pos);
  }
  if (needle_.size() > haystack_.size()) {
    return kNpos;
  }
  // A match at i in `haystack_` corresponds to a match at
  // reversed_max_start_ - i in `reversed_haystack_`.
  pos = std::min(pos, haystack_.size() - needle_.size());
  if (!reversed_finder_.has_value()) {
    // Later calls only search in haystack_[0, pos + needle_.size()).
    reversed_haystack_.assign(haystack_.rend() - (pos + needle_.size()),
                              haystack_.rend());
    reversed_needle_.assign(needle_.rbegin(), needle_.rend());
    reversed_searcher_.emplace(reversed_needle_);
    reversed_finder_.emplace(reversed_haystack_, *reversed_searcher_);
    reversed_max_start_ = pos;
  }
  ABSL_DCHECK_LE(pos, reversed_max_start_);
  const size_t found = reversed_finder_->Find(reversed_max_start_ - pos);
  if (found == kNpos) {
    return kNpos;
  }
  return reversed_max_start_ - found;
}

}  // namespace googlesql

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

// Helpers for conversion from GoogleSQL values to JSON strings.

#ifndef GOOGLESQL_PUBLIC_FUNCTIONS_JSON_FORMAT_H_
#define GOOGLESQL_PUBLIC_FUNCTIONS_JSON_FORMAT_H_

#include <string>

#include "googlesql/public/functions/json_format_helpers.h"  
#include "googlesql/public/json_value.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/value.h"
#include "absl/status/status.h"

namespace googlesql {
namespace functions {

// Appends the given JSON to 'output'.
void JsonFromJson(JSONValueConstRef value, JsonPrettyPrinter* pretty_printer,
                  std::string* output);

// Appends the JSON equivalent of the provided value to JSON. Returns an error
// and abandons appending to 'output' if it is greater than
// pretty_printer->max_json_output_size() in size.
// 'json_parsing_options' is used when the input is an unparsed JSON value.
absl::Status JsonFromValue(
    const Value& value, JsonPrettyPrinter* pretty_printer, std::string* output,
    const JSONParsingOptions& json_parsing_options = JSONParsingOptions());

// Same as above, but uses 'language_options' (e.g., product mode and
// JSON/type-specific formatting features) and 'canonicalize_zero' (if true,
// removes the sign from signed zero for float/double values).
// TODO: b/229630590, b/234865076 - Remove canonicalize_zero once all engines
// have rolled out this behavior.
absl::Status JsonFromValue(const Value& value,
                           const LanguageOptions& language_options,
                           JsonPrettyPrinter* pretty_printer,
                           std::string* output, bool canonicalize_zero = false);

}  // namespace functions
}  // namespace googlesql

#endif  // GOOGLESQL_PUBLIC_FUNCTIONS_JSON_FORMAT_H_

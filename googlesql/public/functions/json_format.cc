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

#include "googlesql/public/functions/json_format.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "googlesql/common/errors.h"
#include "googlesql/public/functions/json_format_helpers.h"
#include "googlesql/public/functions/to_json.h"
#include "googlesql/public/json_value.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/type.h"
#include "googlesql/public/type.pb.h"
#include "googlesql/public/uuid_value.h"
#include "googlesql/public/value.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "googlesql/base/status_builder.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace functions {

void JsonFromJson(JSONValueConstRef value, JsonPrettyPrinter* pretty_printer,
                  std::string* output) {
  if (!pretty_printer->pretty_print()) {
    absl::StrAppend(output, value.ToString());
    return;
  }
  std::string json_string = value.Format();
  std::vector<absl::string_view> lines = absl::StrSplit(json_string, '\n');

  bool first_line = true;
  for (absl::string_view line : lines) {
    if (!first_line) {
      pretty_printer->AppendNewlineAndIndent(output);
    }
    first_line = false;
    absl::StrAppend(output, line);
  }
}

namespace {

// Shared recursive helper for JsonFromValue overloads. If `language_options`
// is non-null, it is forwarded directly to ToJson for TYPE_VARIANT values.
// Otherwise, `lazy_language_options` is initialized at most once (on the first
// TYPE_VARIANT) from `pretty_printer->product_mode()` and
// `json_parsing_options.wide_number_mode`, avoiding LanguageOptions allocations
// on non-VARIANT inputs and across nested VARIANTs.
absl::Status JsonFromValueImpl(
    const Value& value, JsonPrettyPrinter* pretty_printer, std::string* output,
    const JSONParsingOptions& json_parsing_options,
    const LanguageOptions* /*absl_nullable*/ language_options,
    std::optional<LanguageOptions>& lazy_language_options) {
  if (value.is_null()) {
    output->append("null");
    return absl::OkStatus();
  }

  // Check the output size before and after appending data. We want to return
  // an error early for individual struct fields, for instance, as well as
  // after the fact if we detect that an appended string is too large.
  GOOGLESQL_RETURN_IF_ERROR(pretty_printer->CheckOutputSize(*output));

  const ProductMode product_mode = language_options != nullptr
                                       ? language_options->product_mode()
                                       : pretty_printer->product_mode();

  switch (value.type_kind()) {
    case TYPE_BOOL:
      JsonFromNumericOrBool(value.bool_value(), output);
      break;
    case TYPE_INT32:
      JsonFromNumericOrBool(value.int32_value(), output);
      break;
    case TYPE_UINT32:
      JsonFromNumericOrBool(value.uint32_value(), output);
      break;
    case TYPE_INT64:
      JsonFromNumericOrBool(value.int64_value(), output);
      break;
    case TYPE_UINT64:
      JsonFromNumericOrBool(value.uint64_value(), output);
      break;
    case TYPE_FLOAT:
      JsonFromNumericOrBool(value.float_value(), output,
                            json_parsing_options.canonicalize_zero);
      break;
    case TYPE_DOUBLE:
      JsonFromNumericOrBool(value.double_value(), output,
                            json_parsing_options.canonicalize_zero);
      break;
    case TYPE_NUMERIC:
      JsonFromNumericOrBool(value.numeric_value(), output);
      break;
    case TYPE_BIGNUMERIC:
      JsonFromNumericOrBool(value.bignumeric_value(), output);
      break;
    case TYPE_STRING:
      JsonFromString(value.string_value(), output);
      break;
    case TYPE_BYTES:
      JsonFromBytes(value.bytes_value(), output);
      break;
    case TYPE_TIMESTAMP:
      GOOGLESQL_RETURN_IF_ERROR(JsonFromTimestamp(value.ToUnixPicos(), output));
      break;
    case TYPE_DATE:
      GOOGLESQL_RETURN_IF_ERROR(JsonFromDate(value.date_value(), output));
      break;
    case TYPE_DATETIME:
      GOOGLESQL_RETURN_IF_ERROR(JsonFromDatetime(value.datetime_value(), output));
      break;
    case TYPE_TIME:
      GOOGLESQL_RETURN_IF_ERROR(JsonFromTime(value.time_value(), output));
      break;
    case TYPE_INTERVAL:
      GOOGLESQL_RETURN_IF_ERROR(JsonFromInterval(value.interval_value(), output));
      break;
    case TYPE_UUID: {
      GOOGLESQL_ASSIGN_OR_RETURN(const UuidValue uuid_value, value.uuid_value());
      JsonFromString(uuid_value.ToString(), output);
      break;
    }
    case TYPE_JSON:
      if (value.is_unparsed_json()) {
        auto input_json = JSONValue::ParseJSONString(
            value.json_value_unparsed(), json_parsing_options);
        if (!input_json.ok()) {
          return MakeEvalError() << input_json.status().message();
        }
        JsonFromJson(input_json->GetConstRef(), pretty_printer, output);
      } else {
        GOOGLESQL_RET_CHECK(value.is_validated_json());
        JsonFromJson(value.json_value(), pretty_printer, output);
      }
      break;
    case TYPE_STRUCT: {
      if (value.fields().empty()) {
        absl::StrAppend(output, "{}");
        break;
      }

      output->push_back('{');
      pretty_printer->IncreaseIndent();

      int field_index = 0;
      const StructType* struct_type = value.type()->AsStruct();
      for (const auto& field_value : value.fields()) {
        if (field_index != 0) {
          output->push_back(',');
        }
        pretty_printer->AppendNewlineAndIndent(output);
        JsonFromString(struct_type->field(field_index).name, output);
        output->push_back(':');
        pretty_printer->AppendSeparator(output);
        GOOGLESQL_RETURN_IF_ERROR(JsonFromValueImpl(
            field_value, pretty_printer, output, json_parsing_options,
            language_options, lazy_language_options));

        ++field_index;
      }

      pretty_printer->DecreaseIndent();
      pretty_printer->AppendNewlineAndIndent(output);
      output->push_back('}');
      break;
    }
    case TYPE_ARRAY: {
      if (value.elements().empty()) {
        absl::StrAppend(output, "[]");
        break;
      }

      output->push_back('[');
      pretty_printer->IncreaseIndent();

      bool first_element = true;
      for (const auto& element_value : value.elements()) {
        if (!first_element) {
          output->push_back(',');
        }
        first_element = false;
        pretty_printer->AppendNewlineAndIndent(output);
        GOOGLESQL_RETURN_IF_ERROR(JsonFromValueImpl(
            element_value, pretty_printer, output, json_parsing_options,
            language_options, lazy_language_options));
      }

      pretty_printer->DecreaseIndent();
      pretty_printer->AppendNewlineAndIndent(output);
      output->push_back(']');
      break;
    }
    case TYPE_ENUM:
      if (absl::StatusOr<absl::string_view> name = value.EnumName();
          name.ok()) {
        JsonFromString(*name, output);
      } else {
        JsonFromNumericOrBool(value.enum_value(), output);
      }
      break;
    case TYPE_RANGE: {
      // RANGE is formatted the same way as STRUCT: (broken link)
      output->push_back('{');
      pretty_printer->IncreaseIndent();

      pretty_printer->AppendNewlineAndIndent(output);
      JsonFromString("start", output);
      output->push_back(':');
      pretty_printer->AppendSeparator(output);
      GOOGLESQL_RETURN_IF_ERROR(JsonFromValueImpl(value.start(), pretty_printer, output,
                                        json_parsing_options, language_options,
                                        lazy_language_options));

      output->push_back(',');
      pretty_printer->AppendNewlineAndIndent(output);
      JsonFromString("end", output);
      output->push_back(':');
      pretty_printer->AppendSeparator(output);
      GOOGLESQL_RETURN_IF_ERROR(JsonFromValueImpl(value.end(), pretty_printer, output,
                                        json_parsing_options, language_options,
                                        lazy_language_options));

      pretty_printer->DecreaseIndent();
      pretty_printer->AppendNewlineAndIndent(output);
      output->push_back('}');
      break;
    }
    case TYPE_VARIANT: {
      // Per (broken link), TO_JSON_STRING(variant, pretty) is
      // defined as TO_JSON_STRING(TO_JSON(variant), pretty).
      const LanguageOptions* effective_options = language_options;
      if (effective_options == nullptr) {
        if (!lazy_language_options.has_value()) {
          lazy_language_options.emplace();
          lazy_language_options->set_product_mode(
              pretty_printer->product_mode());
          if (json_parsing_options.wide_number_mode ==
              JSONParsingOptions::WideNumberMode::kExact) {
            lazy_language_options->EnableLanguageFeature(
                FEATURE_JSON_STRICT_NUMBER_PARSING);
          }
        }
        effective_options = &*lazy_language_options;
      }
      GOOGLESQL_ASSIGN_OR_RETURN(
          JSONValue json_val,
          ToJson(value, /*stringify_wide_numbers=*/false, *effective_options,
                 json_parsing_options.canonicalize_zero));
      JsonFromJson(json_val.GetConstRef(), pretty_printer, output);
      break;
    }
    default:
      return ::googlesql_base::UnimplementedErrorBuilder()
             << "Unsupported argument type "
             << value.type()->ShortTypeName(product_mode)
             << " for TO_JSON_STRING.";
  }

  GOOGLESQL_RETURN_IF_ERROR(pretty_printer->CheckOutputSize(*output));

  return absl::OkStatus();
}

}  // namespace

absl::Status JsonFromValue(const Value& value,
                           JsonPrettyPrinter* pretty_printer,
                           std::string* output,
                           const JSONParsingOptions& json_parsing_options) {
  std::optional<LanguageOptions> lazy_language_options;
  return JsonFromValueImpl(value, pretty_printer, output, json_parsing_options,
                           /*language_options=*/nullptr, lazy_language_options);
}

absl::Status JsonFromValue(const Value& value,
                           const LanguageOptions& language_options,
                           JsonPrettyPrinter* pretty_printer,
                           std::string* output, bool canonicalize_zero) {
  std::optional<LanguageOptions> unused_lazy_options;
  const JSONParsingOptions json_parsing_options{
      .wide_number_mode = (language_options.LanguageFeatureEnabled(
                               FEATURE_JSON_STRICT_NUMBER_PARSING)
                               ? JSONParsingOptions::WideNumberMode::kExact
                               : JSONParsingOptions::WideNumberMode::kRound),
      .canonicalize_zero = canonicalize_zero,
  };
  return JsonFromValueImpl(value, pretty_printer, output, json_parsing_options,
                           &language_options, unused_lazy_options);
}

}  // namespace functions
}  // namespace googlesql

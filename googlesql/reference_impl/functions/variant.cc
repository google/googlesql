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

#include "googlesql/reference_impl/functions/variant.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "googlesql/public/cast.h"
#include "googlesql/public/functions/json_internal.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/public/variant_value.h"
#include "googlesql/reference_impl/evaluation.h"
#include "googlesql/reference_impl/function.h"
#include "googlesql/reference_impl/tuple.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace {

// Implements IS_VARIANT_NULL(VARIANT) -> BOOL.
// Returns true if the input holds a Variant null, and false for all other
// values (including when the input is a SQL NULL Variant).
class IsVariantNullFunction : public SimpleBuiltinScalarFunction {
 public:
  IsVariantNullFunction(FunctionKind kind, const Type* output_type)
      : SimpleBuiltinScalarFunction(kind, output_type) {}

  absl::StatusOr<Value> Eval(absl::Span<const TupleData* const> params,
                             absl::Span<const Value> args,
                             EvaluationContext* context) const override {
    GOOGLESQL_RET_CHECK_EQ(args.size(), 1);
    const Value& variant_arg = args[0];

    GOOGLESQL_RET_CHECK(variant_arg.is_valid());
    GOOGLESQL_RET_CHECK(variant_arg.type()->IsVariant());
    if (variant_arg.is_null()) {
      return Value::Bool(false);
    }

    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView view, variant_arg.variant_value());
    return Value::Bool(view.IsVariantNull());
  }
};

// Extracts the child value at `key` if `current` is an object and `key` exists.
// Returns std::nullopt otherwise.
absl::StatusOr<std::optional<VariantValueView>> ExtractObjectMember(
    const VariantValueView& current, absl::string_view key) {
  if (!current.IsObject()) {
    return std::nullopt;
  }
  return current.GetKeyValue(key);
}

// Extracts the element at `index` if `current` is an array and `index` is in
// bounds. Marks `context` as having non-deterministic output when extracting
// an in-bounds element from an unordered SQL ARRAY with more than one element.
absl::StatusOr<std::optional<VariantValueView>> ExtractArrayElement(
    const VariantValueView& current, int64_t index,
    EvaluationContext* context) {
  if (!current.IsArray()) {
    return std::nullopt;
  }
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<VariantValueView> child,
                   current.GetElement(index));
  if (child.has_value() && context != nullptr &&
      context->IsDeterministicOutput()) {
    const Type* unprojected_type = current.GetUnprojectedType();
    if (unprojected_type != nullptr && unprojected_type->IsArray()) {
      GOOGLESQL_ASSIGN_OR_RETURN(Value sql_array, current.GetUnprojectedValue());
      MaybeSetNonDeterministicArrayOutput(sql_array, context);
    }
  }
  return child;
}

// Extracts the child VariantValueView from `current` for the given
// `subscript_arg` (a STRING object key or INT64 0-based array index).
// If `context` is non-null, marks it as having non-deterministic output when
// extracting an in-bounds element from an unordered SQL ARRAY with more than
// one element.
// Returns std::nullopt if the target type does not match, the key is missing,
// or the index is out of bounds.
absl::StatusOr<std::optional<VariantValueView>> ExtractSubscriptChild(
    const VariantValueView& current, const Value& subscript_arg,
    EvaluationContext* context) {
  if (subscript_arg.type_kind() == TYPE_STRING) {
    return ExtractObjectMember(current, subscript_arg.string_value());
  }
  if (subscript_arg.type_kind() == TYPE_INT64) {
    return ExtractArrayElement(current, subscript_arg.int64_value(), context);
  }
  GOOGLESQL_RET_CHECK_FAIL() << "Unsupported subscript type: "
                   << subscript_arg.type()->ShortTypeName(PRODUCT_INTERNAL);
}

// Implements VARIANT subscript access for string (object key) and int64 (array
// offset).
class VariantSubscriptFunction : public SimpleBuiltinScalarFunction {
 public:
  VariantSubscriptFunction(FunctionKind kind, const Type* output_type)
      : SimpleBuiltinScalarFunction(kind, output_type) {}

  absl::StatusOr<Value> Eval(absl::Span<const TupleData* const> params,
                             absl::Span<const Value> args,
                             EvaluationContext* context) const override {
    GOOGLESQL_RET_CHECK_EQ(args.size(), 2);
    const Value& variant_arg = args[0];
    const Value& subscript_arg = args[1];

    GOOGLESQL_RET_CHECK(variant_arg.is_valid());
    GOOGLESQL_RET_CHECK(subscript_arg.is_valid());
    GOOGLESQL_RET_CHECK(variant_arg.type()->IsVariant());
    if (variant_arg.is_null() || subscript_arg.is_null()) {
      return Value::Null(output_type());
    }

    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView current, variant_arg.variant_value());
    GOOGLESQL_ASSIGN_OR_RETURN(std::optional<VariantValueView> child,
                     ExtractSubscriptChild(current, subscript_arg, context));
    if (!child.has_value()) {
      return Value::Null(output_type());
    }
    return child->ToVariantValue();
  }
};

// Navigates a singular strict-mode JSONPath against `variant`, returning the
// matched VariantValueView or std::nullopt if `variant` is SQL NULL or the path
// does not resolve. Validates `json_path` before checking `variant.is_null()`
// so invalid QUERY_CONST paths still fail on SQL NULL inputs.
// If `context` is non-null, marks it as having non-deterministic output when
// extracting an in-bounds element from an unordered SQL ARRAY with more than
// one element.
absl::StatusOr<std::optional<VariantValueView>> NavigateVariantPath(
    const Value& variant, absl::string_view json_path,
    EvaluationContext* context) {
  GOOGLESQL_RET_CHECK(variant.is_valid());
  GOOGLESQL_RET_CHECK(variant.type()->IsVariant());
  GOOGLESQL_ASSIGN_OR_RETURN(
      std::unique_ptr<functions::json_internal::StrictJSONPathIterator>
          path_iterator,
      functions::json_internal::StrictJSONPathIterator::Create(
          json_path, /*enable_lax_mode=*/false));
  if (variant.is_null()) {
    return std::nullopt;
  }
  GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView current, variant.variant_value());
  if (current.is_null()) {
    return std::nullopt;
  }

  // Token 0 is always the root '$' token (std::monostate); skip it.
  path_iterator->Rewind();
  for (++(*path_iterator); !path_iterator->End(); ++(*path_iterator)) {
    const functions::json_internal::StrictJSONPathToken& token =
        **path_iterator;
    std::optional<VariantValueView> child;
    if (std::optional<std::string> key = token.MaybeGetUnescapedObjectKey();
        key.has_value()) {
      GOOGLESQL_ASSIGN_OR_RETURN(child, ExtractObjectMember(current, *key));
    } else if (const int64_t* index = token.MaybeGetArrayIndex();
               index != nullptr) {
      GOOGLESQL_ASSIGN_OR_RETURN(child, ExtractArrayElement(current, *index, context));
    } else {
      GOOGLESQL_RET_CHECK_FAIL() << "Unexpected JSONPath token after root '$'";
    }
    if (!child.has_value()) {
      return std::nullopt;
    }
    current = std::move(*child);
  }

  return current;
}

// Evaluates VARIANT_QUERY(variant, json_path) -> VARIANT.
absl::StatusOr<Value> EvaluateVariantQuery(const Value& variant,
                                           absl::string_view json_path,
                                           EvaluationContext* context) {
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<VariantValueView> view,
                   NavigateVariantPath(variant, json_path, context));
  if (!view.has_value()) {
    return Value::NullVariant();
  }
  return view->ToVariantValue();
}

// Implements VARIANT_QUERY(VARIANT, STRING) -> VARIANT.
// Extracts a sub-element from a VARIANT value at the given singular JSONPath.
class VariantQueryFunction : public SimpleBuiltinScalarFunction {
 public:
  VariantQueryFunction(FunctionKind kind, const Type* output_type)
      : SimpleBuiltinScalarFunction(kind, output_type) {}

  absl::StatusOr<Value> Eval(absl::Span<const TupleData* const> params,
                             absl::Span<const Value> args,
                             EvaluationContext* context) const override {
    GOOGLESQL_RET_CHECK_EQ(args.size(), 2);
    const Value& variant_arg = args[0];
    const Value& path_arg = args[1];

    GOOGLESQL_RET_CHECK(variant_arg.is_valid());
    GOOGLESQL_RET_CHECK(path_arg.is_valid());
    GOOGLESQL_RET_CHECK(variant_arg.type()->IsVariant());
    GOOGLESQL_RET_CHECK_EQ(path_arg.type_kind(), TYPE_STRING);
    if (path_arg.is_null()) {
      return Value::Null(output_type());
    }

    return EvaluateVariantQuery(variant_arg, path_arg.string_value(), context);
  }
};

bool IsSupportedVariantQueryStringType(TypeKind kind) {
  switch (kind) {
    case TYPE_STRING:
    case TYPE_BOOL:
    case TYPE_INT32:
    case TYPE_INT64:
    case TYPE_UINT32:
    case TYPE_UINT64:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
    case TYPE_NUMERIC:
    case TYPE_BIGNUMERIC:
    case TYPE_DATE:
    case TYPE_TIME:
    case TYPE_DATETIME:
    case TYPE_TIMESTAMP:
    case TYPE_INTERVAL:
    case TYPE_ENUM:
    case TYPE_UUID:
      return true;
    default:
      return false;
  }
}

// Evaluates VARIANT_QUERY_STRING(variant, json_path) -> STRING.
// Navigates `variant` using `NavigateVariantPath`, then casts the extracted
// value to STRING if its exposed type is in the supported scalar allowlist.
// Returns SQL NULL STRING for all other values (including SQL NULL inputs,
// missing paths, Variant null, containers, and unsupported types).
absl::StatusOr<Value> EvaluateVariantQueryString(const Value& variant,
                                                 absl::string_view json_path,
                                                 EvaluationContext* context) {
  GOOGLESQL_RET_CHECK(context != nullptr);
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<VariantValueView> maybe_view,
                   NavigateVariantPath(variant, json_path, context));
  if (!maybe_view.has_value()) {
    return Value::NullString();
  }
  const VariantValueView& view = *maybe_view;
  if (view.IsVariantNull() || !view.IsPrimitive()) {
    return Value::NullString();
  }
  GOOGLESQL_ASSIGN_OR_RETURN(Value exposed, view.GetPrimitiveValue());
  if (!IsSupportedVariantQueryStringType(exposed.type_kind())) {
    return Value::NullString();
  }

  GOOGLESQL_ASSIGN_OR_RETURN(Value casted,
                   CastValue(exposed, context->GetDefaultTimeZone(),
                             context->GetLanguageOptions(), types::StringType(),
                             /*catalog=*/nullptr, /*canonicalize_zero=*/true));
  if (exposed.type()->IsFloatingPoint()) {
    context->SetNonDeterministicOutput();
  }
  return casted;
}

// Implementation of: VARIANT_QUERY_STRING(VARIANT[, STRING]) -> STRING.
// Extracts a scalar value at the given singular JSONPath (defaulting to "$")
// and casts it to STRING if its exposed type is in the supported scalar
// allowlist, returning SQL NULL STRING otherwise.
class VariantQueryStringFunction : public SimpleBuiltinScalarFunction {
 public:
  VariantQueryStringFunction(FunctionKind kind, const Type* output_type)
      : SimpleBuiltinScalarFunction(kind, output_type) {}

  absl::StatusOr<Value> Eval(absl::Span<const TupleData* const> params,
                             absl::Span<const Value> args,
                             EvaluationContext* context) const override {
    GOOGLESQL_RET_CHECK(args.size() == 1 || args.size() == 2);
    const Value& variant_arg = args[0];
    GOOGLESQL_RET_CHECK(variant_arg.is_valid());
    GOOGLESQL_RET_CHECK(variant_arg.type()->IsVariant());

    absl::string_view json_path = "$";
    if (args.size() == 2) {
      const Value& path_arg = args[1];
      GOOGLESQL_RET_CHECK(path_arg.is_valid());
      GOOGLESQL_RET_CHECK_EQ(path_arg.type_kind(), TYPE_STRING);
      if (path_arg.is_null()) {
        return Value::Null(output_type());
      }
      json_path = path_arg.string_value();
    }

    return EvaluateVariantQueryString(variant_arg, json_path, context);
  }
};

// Evaluates VARIANT_TYPE(variant) under `product_mode`, returning the top-level
// runtime type category string or SQL NULL STRING if `variant` is SQL NULL.
absl::StatusOr<Value> EvaluateVariantType(const Value& variant,
                                          ProductMode product_mode) {
  GOOGLESQL_RET_CHECK(variant.is_valid());
  GOOGLESQL_RET_CHECK(variant.type()->IsVariant());

  if (variant.is_null()) {
    return Value::NullString();
  }

  GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView view, variant.variant_value());
  if (view.IsVariantNull()) {
    return Value::String("VARIANT_NULL");
  }
  if (view.IsObject()) {
    return Value::String("OBJECT");
  }
  if (view.IsArray()) {
    return Value::String("ARRAY");
  }
  if (view.IsPrimitive()) {
    GOOGLESQL_ASSIGN_OR_RETURN(Value primitive, view.GetPrimitiveValue());
    return Value::String(primitive.type()->TypeName(product_mode));
  }
  const Type* unprojected_type = view.GetUnprojectedType();
  GOOGLESQL_RET_CHECK(unprojected_type != nullptr);
  if (!unprojected_type->IsJson()) {
    return Value::String(unprojected_type->TypeName(product_mode));
  }
  // Valid JSON values are always projected as VARIANT_NULL, OBJECT, ARRAY, or a
  // primitive above. Reaching here with TYPE_JSON means unvalidated JSON
  // failed to parse; surface that parse error and never return "JSON".
  GOOGLESQL_RETURN_IF_ERROR(view.GetUnprojectedValue().status());
  GOOGLESQL_RET_CHECK_FAIL()
      << "Unexpected valid JSON value was not projected by VariantValueView";
}

// Implementation of: VARIANT_TYPE(VARIANT) -> STRING.
// Returns the top-level runtime type category of a VARIANT value.
class VariantTypeFunction : public SimpleBuiltinScalarFunction {
 public:
  VariantTypeFunction(FunctionKind kind, const Type* output_type)
      : SimpleBuiltinScalarFunction(kind, output_type) {}

  absl::StatusOr<Value> Eval(absl::Span<const TupleData* const> params,
                             absl::Span<const Value> args,
                             EvaluationContext* context) const override {
    GOOGLESQL_RET_CHECK_EQ(args.size(), 1);
    return EvaluateVariantType(args[0],
                               context->GetLanguageOptions().product_mode());
  }
};

}  // namespace

void RegisterBuiltinVariantFunctions() {
  BuiltinFunctionRegistry::RegisterScalarFunction(
      {FunctionKind::kIsVariantNull},
      [](FunctionKind kind, const Type* output_type) {
        return new IsVariantNullFunction(kind, output_type);
      });
  BuiltinFunctionRegistry::RegisterScalarFunction(
      {FunctionKind::kVariantSubscript},
      [](FunctionKind kind, const Type* output_type) {
        return new VariantSubscriptFunction(kind, output_type);
      });
  BuiltinFunctionRegistry::RegisterScalarFunction(
      {FunctionKind::kVariantQuery},
      [](FunctionKind kind, const Type* output_type) {
        return new VariantQueryFunction(kind, output_type);
      });
  BuiltinFunctionRegistry::RegisterScalarFunction(
      {FunctionKind::kVariantQueryString},
      [](FunctionKind kind, const Type* output_type) {
        return new VariantQueryStringFunction(kind, output_type);
      });
  BuiltinFunctionRegistry::RegisterScalarFunction(
      {FunctionKind::kVariantType},
      [](FunctionKind kind, const Type* output_type) {
        return new VariantTypeFunction(kind, output_type);
      });
}

}  // namespace googlesql

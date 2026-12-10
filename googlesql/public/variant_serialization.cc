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

#include "googlesql/public/variant_serialization.h"

#include <string>
#include <utility>

#include "googlesql/public/language_options.h"
#include "googlesql/public/type.h"
#include "googlesql/public/type.pb.h"
#include "googlesql/public/types/declarative_type.h"
#include "googlesql/public/types/map_type.h"
#include "googlesql/public/types/type_deserializer.h"
#include "googlesql/public/value.h"
#include "googlesql/public/value.pb.h"
#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "googlesql/base/ret_check.h"
#include "googlesql/base/status_macros.h"

namespace googlesql {
namespace internal {

namespace {

// Recursively invokes `visitor` on `type`, its `DeclarativeType` backing type
// (if any), and all `ComponentTypes()`. Recursion depth is bounded by
// `TypeFactoryOptions::nesting_depth_limit` for in-memory types and protobuf
// `ParseFromString`'s recursion limit on the wire, matching other `Type`
// traversals.
absl::Status VisitType(const Type* type,
                       absl::FunctionRef<absl::Status(const Type*)> visitor) {
  GOOGLESQL_RET_CHECK(type != nullptr);
  GOOGLESQL_RETURN_IF_ERROR(visitor(type));
  if (type->IsDeclarativeType()) {
    GOOGLESQL_RETURN_IF_ERROR(VisitType(
        type->AsDeclarativeType()->descriptor().backing_type(), visitor));
  }
  for (const Type* component_type : type->ComponentTypes()) {
    GOOGLESQL_RETURN_IF_ERROR(VisitType(component_type, visitor));
  }
  return absl::OkStatus();
}

// Validates that `type` (and all nested component/backing types) can be
// serialized into `ValueProto::Variant` without an external
// `FileDescriptorSetMap`.
//
// TODO: Add a `Value::Serialize(ValueProto*,
// FileDescriptorSetMap*)` overload to support `PROTO` and `ENUM` inner types.
absl::Status ValidateVariantSerializableType(const Type* root_type) {
  return VisitType(root_type, [](const Type* type) -> absl::Status {
    if (type->IsProto()) {
      return absl::UnimplementedError(
          "VARIANT serialization does not support PROTO types");
    }
    if (type->IsEnum()) {
      return absl::UnimplementedError(
          "VARIANT serialization does not support ENUM types");
    }
    return absl::OkStatus();
  });
}

// Validates that every `TYPE_MAP` inside a deserialized `VARIANT` inner type
// has a groupable key type, matching `TypeFactory::MakeMapType(...,
// LanguageOptions)` (`TypeDeserializer` calls the 2-arg `MakeMapType` overload
// without `LanguageOptions`; see b/489186475).
absl::Status ValidateVariantDeserializedMapKeys(const Type* root_type) {
  return VisitType(root_type, [](const Type* type) -> absl::Status {
    if (type->IsMap()) {
      static const absl::NoDestructor<LanguageOptions> kMaxLanguageOptions(
          LanguageOptions::MaximumFeatures());
      std::string no_grouping_type;
      if (!type->AsMap()->key_type()->SupportsGrouping(*kMaxLanguageOptions,
                                                       &no_grouping_type)) {
        return absl::InvalidArgumentError(absl::StrCat(
            "MAP key type ", no_grouping_type, " is not groupable"));
      }
    }
    return absl::OkStatus();
  });
}

}  // namespace

absl::Status ValidateTypeForVariant(const Type* root_type) {
  return VisitType(root_type, [root_type](const Type* type) -> absl::Status {
    // At the root level, direct nesting of a VARIANT is disallowed (nested
    // variants are flattened). VARIANT is permitted inside container types
    // (e.g. ARRAY<VARIANT>). MEASURE, ROW, TABLE, and COLUMN_LIST_SPEC types
    // are disallowed both at the root level and recursively within any
    // container types.
    if ((type == root_type && type->IsVariant()) || type->IsMeasureType() ||
        type->IsRow() || type->IsTable() || type->IsColumnListSpec()) {
      return absl::InternalError(
          absl::StrCat("Variant cannot be constructed using type: ",
                       root_type->ShortTypeName(PRODUCT_INTERNAL)));
    }
    return absl::OkStatus();
  });
}

absl::Status SerializeVariantValue(const Value& inner_value,
                                   ValueProto* value_proto) {
  GOOGLESQL_RETURN_IF_ERROR(ValidateVariantSerializableType(inner_value.type()));

  TypeProto inner_type_proto;
  GOOGLESQL_RETURN_IF_ERROR(inner_value.type()->SerializeToProtoAndFileDescriptors(
      &inner_type_proto));

  std::string serialized_inner_type;
  GOOGLESQL_RET_CHECK(inner_type_proto.SerializeToString(&serialized_inner_type));

  ValueProto::Variant* variant_proto = value_proto->mutable_variant_value();
  absl::Status status =
      inner_value.Serialize(variant_proto->mutable_inner_value());
  if (!status.ok()) {
    value_proto->clear_variant_value();
    return status;
  }
  variant_proto->set_serialized_inner_type(std::move(serialized_inner_type));
  return absl::OkStatus();
}

absl::StatusOr<Value> DeserializeVariantValue(
    const ValueProto& value_proto, const TypeDeserializer& type_deserializer) {
  GOOGLESQL_RET_CHECK(value_proto.has_variant_value());
  const ValueProto::Variant& variant_proto = value_proto.variant_value();
  if (!variant_proto.has_serialized_inner_type() ||
      !variant_proto.has_inner_value()) {
    return absl::InvalidArgumentError(
        "VARIANT proto must have serialized_inner_type and inner_value");
  }
  if (variant_proto.inner_value().value_case() == ValueProto::VALUE_NOT_SET) {
    return absl::InvalidArgumentError(
        "VARIANT proto inner_value must have a value set");
  }

  TypeProto inner_type_proto;
  if (!inner_type_proto.ParseFromString(
          variant_proto.serialized_inner_type())) {
    return absl::InvalidArgumentError(
        "Failed to parse VARIANT serialized_inner_type as TypeProto");
  }

  GOOGLESQL_ASSIGN_OR_RETURN(const Type* inner_type,
                   type_deserializer.Deserialize(inner_type_proto));
  GOOGLESQL_RET_CHECK(inner_type != nullptr);
  if (absl::Status status = ValidateTypeForVariant(inner_type); !status.ok()) {
    return absl::InvalidArgumentError(status.message());
  }
  GOOGLESQL_RETURN_IF_ERROR(ValidateVariantDeserializedMapKeys(inner_type));

  GOOGLESQL_ASSIGN_OR_RETURN(Value inner_value,
                   Value::Deserialize(variant_proto.inner_value(), inner_type,
                                      type_deserializer));
  GOOGLESQL_RET_CHECK(!inner_value.is_null());
  return Value::Variant(std::move(inner_value));
}

}  // namespace internal
}  // namespace googlesql

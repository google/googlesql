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

#ifndef GOOGLESQL_PUBLIC_VARIANT_SERIALIZATION_H_
#define GOOGLESQL_PUBLIC_VARIANT_SERIALIZATION_H_

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace googlesql {

class Type;
class TypeDeserializer;
class Value;
class ValueProto;

namespace internal {

// Validates that `type` (and its component/backing types) can be wrapped in a
// `TYPE_VARIANT` `Value`.
absl::Status ValidateTypeForVariant(const Type* type);

// Serializes the unwrapped non-null `inner_value` of a `TYPE_VARIANT` `Value`
// into `value_proto`'s `variant_value` field. SQL NULL of type `VARIANT`
// (`Value::NullVariant()`) is handled upstream in `Value::Serialize` (leaving
// `value_proto` unset); `Value::VariantNull()` is non-null (`JSON "null"`) and
// is serialized here like any other inner value.
//
// Returns `kUnimplemented` for unsupported inner types (`PROTO`, `ENUM`) and
// leaves `value_proto` unchanged on error.
// TODO: Accept `FileDescriptorSetMap*` to support `PROTO` and
// `ENUM` inner types.
absl::Status SerializeVariantValue(const Value& inner_value,
                                   ValueProto* value_proto);

// Deserializes a non-null `TYPE_VARIANT` `Value` from `value_proto` using
// `type_deserializer` to instantiate the inner `Type`. SQL NULL of type
// `VARIANT` (`VALUE_NOT_SET`) is handled upstream in `Value::Deserialize`;
// `Value::VariantNull()` is deserialized here from `TYPE_JSON` `"null"`.
absl::StatusOr<Value> DeserializeVariantValue(
    const ValueProto& value_proto, const TypeDeserializer& type_deserializer);

}  // namespace internal
}  // namespace googlesql

#endif  // GOOGLESQL_PUBLIC_VARIANT_SERIALIZATION_H_

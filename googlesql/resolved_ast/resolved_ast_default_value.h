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

#ifndef GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DEFAULT_VALUE_H_
#define GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DEFAULT_VALUE_H_

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "googlesql/public/function.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/types/type_modifiers.h"
#include "googlesql/public/types/type_parameters.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_collation.h"
#include "googlesql/resolved_ast/resolved_column.h"

namespace googlesql {
namespace internal {

// Helper for IsDefaultValue to allow template partial specialization,
// which we can do with a class but not with a function.
template <class T>
struct TestIsDefaultValue {
  static bool IsDefaultValue(const T& value) {
    static_assert(std::is_pod<T>::value,
                  "Customize IsDefaultValue for non-POD types");
    return value == T();
  }
};
template <class T>
struct TestIsDefaultValue<std::unique_ptr<T>> {
  static bool IsDefaultValue(const std::unique_ptr<T>& value) {
    return value == nullptr;
  }
};
template <class T>
struct TestIsDefaultValue<std::shared_ptr<T>> {
  static bool IsDefaultValue(const std::shared_ptr<T>& value) {
    return value == nullptr;
  }
};
template <class T>
struct TestIsDefaultValue<std::vector<T>> {
  static bool IsDefaultValue(const std::vector<T>& value) {
    return value.empty();
  }
};
template <>
struct TestIsDefaultValue<std::string> {
  static bool IsDefaultValue(const std::string& value) { return value.empty(); }
};
template <>
struct TestIsDefaultValue<Value> {
  static bool IsDefaultValue(const Value& value) { return !value.is_valid(); }
};
template <>
struct TestIsDefaultValue<std::optional<FunctionSignature>> {
  static bool IsDefaultValue(
      const std::optional<FunctionSignature>& signature) {
    return !signature.has_value() || (signature->NumOptionalArguments() == -1 &&
                                      signature->NumRepeatedArguments() == -1);
  }
};
template <>
struct TestIsDefaultValue<std::shared_ptr<ResolvedFunctionCallInfo>> {
  static bool IsDefaultValue(
      const std::shared_ptr<ResolvedFunctionCallInfo>& info) {
    return info == nullptr || info->Is<ResolvedFunctionCallInfo>();
  }
};
template <>
struct TestIsDefaultValue<ResolvedColumn> {
  static bool IsDefaultValue(const ResolvedColumn& column) {
    return !column.IsInitialized();
  }
};
template <>
struct TestIsDefaultValue<TypeParameters> {
  static bool IsDefaultValue(const TypeParameters& type_parameters) {
    return type_parameters.IsEmpty();
  }
};
template <>
struct TestIsDefaultValue<ResolvedCollation> {
  static bool IsDefaultValue(const ResolvedCollation& resolved_collation) {
    return resolved_collation.Empty();
  }
};
template <>
struct TestIsDefaultValue<TypeModifiers> {
  static bool IsDefaultValue(const TypeModifiers& type_modifiers) {
    return type_modifiers.IsEmpty();
  }
};
template <>
struct TestIsDefaultValue<
    ResolvedSetOperationScan::SetOperationColumnMatchMode> {
  static bool IsDefaultValue(
      ResolvedSetOperationScan::SetOperationColumnMatchMode mode) {
    return mode == ResolvedSetOperationScan::BY_POSITION;
  }
};
template <>
struct TestIsDefaultValue<
    ResolvedSetOperationScan::SetOperationColumnPropagationMode> {
  static bool IsDefaultValue(
      ResolvedSetOperationScan::SetOperationColumnPropagationMode mode) {
    return mode == ResolvedSetOperationScan::STRICT;
  }
};
template <>
struct TestIsDefaultValue<ResolvedOption::AssignmentOp> {
  static bool IsDefaultValue(ResolvedOption::AssignmentOp assignment_op) {
    return assignment_op == ResolvedOption::DEFAULT_ASSIGN;
  }
};

// Returns true if `value` is equal to the default value for its type.
// e.g. for pointers, returns true if `value` is nullptr.
// TODO This provides no way to distinguish an unset value from a
// value explicitly set to its default.  Replace this with something
// smarter and more explicit.
template <class T>
inline bool IsDefaultValue(const T& value) {
  return TestIsDefaultValue<T>::IsDefaultValue(value);
}

}  // namespace internal
}  // namespace googlesql

#endif  // GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DEFAULT_VALUE_H_

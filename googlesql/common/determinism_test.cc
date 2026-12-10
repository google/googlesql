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

#include "googlesql/common/determinism.h"

#include "googlesql/common/internal_value.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/json_value.h"
#include "googlesql/public/types/array_type.h"
#include "googlesql/public/types/struct_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "googlesql/testing/test_value.h"
#include "gtest/gtest.h"

namespace googlesql {
namespace {

using ::googlesql::test_values::MakeArrayType;
using ::googlesql::test_values::MakeMapType;
using ::googlesql::test_values::MakeProtoType;
using ::googlesql::test_values::MakeRangeType;
using ::googlesql::test_values::MakeStructType;
using ::googlesql::values::Int64;
using ::googlesql::values::Int64Array;
using ::googlesql::values::Null;

TEST(DeterminismTest, HasFloatingPointScalarTypes) {
  EXPECT_TRUE(HasFloatingPoint(types::FloatType()));
  EXPECT_TRUE(HasFloatingPoint(types::DoubleType()));
  EXPECT_TRUE(HasFloatingPoint(types::GeographyType()));

  EXPECT_FALSE(HasFloatingPoint(types::Int64Type()));
  EXPECT_FALSE(HasFloatingPoint(types::StringType()));
  EXPECT_FALSE(HasFloatingPoint(types::BoolType()));
  EXPECT_FALSE(HasFloatingPoint(types::JsonType()));
  EXPECT_FALSE(HasFloatingPoint(types::VariantType()));
}

TEST(DeterminismTest, HasFloatingPointCompositeTypes) {
  EXPECT_FALSE(HasFloatingPoint(types::Int64ArrayType()));
  EXPECT_TRUE(HasFloatingPoint(types::DoubleArrayType()));

  const StructType* int_struct = MakeStructType({{"a", types::Int64Type()}});
  const StructType* float_struct =
      MakeStructType({{"a", types::Int64Type()}, {"b", types::FloatType()}});
  EXPECT_FALSE(HasFloatingPoint(int_struct));
  EXPECT_TRUE(HasFloatingPoint(float_struct));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* int_map,
                       MakeMapType(types::Int64Type(), types::StringType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* double_map,
                       MakeMapType(types::Int64Type(), types::DoubleType()));
  EXPECT_FALSE(HasFloatingPoint(int_map));
  EXPECT_TRUE(HasFloatingPoint(double_map));
}

TEST(DeterminismTest, HasFloatingPointProtoTypes) {
  EXPECT_TRUE(HasFloatingPoint(
      MakeProtoType(googlesql_test::KitchenSinkPB::descriptor())));
  EXPECT_FALSE(HasFloatingPoint(
      MakeProtoType(googlesql_test::EmptyMessage::descriptor())));
}

TEST(DeterminismTest, HasFloatingPointValueStaticTypes) {
  EXPECT_FALSE(HasFloatingPoint(Value()));
  EXPECT_TRUE(HasFloatingPoint(Value::Float(1.5f)));
  EXPECT_TRUE(HasFloatingPoint(Value::Double(1.5)));
  EXPECT_TRUE(HasFloatingPoint(Value::NullDouble()));
  EXPECT_TRUE(HasFloatingPoint(Value::NullGeography()));
  EXPECT_FALSE(HasFloatingPoint(Value::Int64(42)));
}

TEST(DeterminismTest, HasFloatingPointValueVariantPayloads) {
  EXPECT_TRUE(HasFloatingPoint(test_values::Variant(Value::Double(1.5))));
  EXPECT_FALSE(HasFloatingPoint(test_values::Variant(Value::Int64(42))));
  EXPECT_FALSE(
      HasFloatingPoint(test_values::Variant(Value::Json(JSONValue(1.5)))));
  EXPECT_FALSE(HasFloatingPoint(Value::NullVariant()));
  EXPECT_FALSE(HasFloatingPoint(Value::VariantNull()));
}

TEST(DeterminismTest, HasFloatingPointValueVariantInContainers) {
  EXPECT_TRUE(HasFloatingPoint(
      test_values::Struct({{"v", test_values::Variant(Value::Double(1.25))}})));
  EXPECT_FALSE(HasFloatingPoint(
      test_values::Struct({{"v", test_values::Variant(Value::Int64(1))}})));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_with_variant_double,
      Value::MakeArray(types::VariantArrayType(),
                       {test_values::Variant(Value::Double(1.25))}));
  EXPECT_TRUE(HasFloatingPoint(array_with_variant_double));
  EXPECT_TRUE(
      HasFloatingPoint(test_values::Variant(array_with_variant_double)));

  Value map_with_variant_double = test_values::Map(
      {{Value::String("k"), test_values::Variant(Value::Double(1.25))}});
  EXPECT_TRUE(HasFloatingPoint(map_with_variant_double));
  EXPECT_TRUE(HasFloatingPoint(test_values::Variant(
      test_values::Map({{Value::String("k"), Value::Double(1.25)}}))));
}

TEST(DeterminismTest, HasFloatingPointValueVariantProtoAndUnvalidatedJson) {
  const ProtoType* float_proto_type =
      MakeProtoType(googlesql_test::KitchenSinkPB::descriptor());
  const ProtoType* empty_proto_type =
      MakeProtoType(googlesql_test::EmptyMessage::descriptor());
  EXPECT_TRUE(HasFloatingPoint(
      test_values::Variant(Value::Proto(float_proto_type, {}))));
  EXPECT_FALSE(HasFloatingPoint(
      test_values::Variant(Value::Proto(empty_proto_type, {}))));
  EXPECT_FALSE(HasFloatingPoint(
      test_values::Variant(Value::UnvalidatedJsonString("{invalid"))));
}

TEST(DeterminismTest, HasFloatingPointValueNestedVariantArrayNegative) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_with_variant_int,
      Value::MakeArray(types::VariantArrayType(),
                       {test_values::Variant(Value::Int64(1))}));
  EXPECT_FALSE(HasFloatingPoint(array_with_variant_int));
  EXPECT_FALSE(HasFloatingPoint(test_values::Variant(array_with_variant_int)));
}

TEST(DeterminismTest, HasFloatingPointValueGraphElementWithVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_double,
      test_values::GraphNode({"g"}, "n1",
                             {{"v", test_values::Variant(Value::Double(1.25))}},
                             {"Person"}, "Person"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_int,
      test_values::GraphNode({"g"}, "n2",
                             {{"v", test_values::Variant(Value::Int64(1))}},
                             {"Person"}, "Person"));
  EXPECT_TRUE(HasFloatingPoint(node_with_double));
  EXPECT_FALSE(HasFloatingPoint(node_with_int));
}

TEST(DeterminismTest, HasFloatingPointValueMapWithGraphElementKeyVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_double,
      test_values::GraphNode({"g"}, "n1",
                             {{"v", test_values::Variant(Value::Double(1.25))}},
                             {"Person"}, "Person"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_int,
      test_values::GraphNode({"g"}, "n2",
                             {{"v", test_values::Variant(Value::Int64(1))}},
                             {"Person"}, "Person"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Type* map_type,
      MakeMapType(node_with_double.type(), types::Int64Type()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value map_with_double,
      Value::MakeMap(map_type, {{node_with_double, Int64(1)}}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value map_with_int,
                       Value::MakeMap(map_type, {{node_with_int, Int64(1)}}));
  EXPECT_TRUE(HasFloatingPoint(map_with_double));
  EXPECT_FALSE(HasFloatingPoint(map_with_int));
}

TEST(DeterminismTest, HasFloatingPointValueGraphPathWithVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_double,
      test_values::GraphNode({"g"}, "n1",
                             {{"v", test_values::Variant(Value::Double(1.25))}},
                             {"Person"}, "Person"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value node_with_int,
      test_values::GraphNode({"g"}, "n2",
                             {{"v", test_values::Variant(Value::Int64(1))}},
                             {"Person"}, "Person"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value edge,
      test_values::GraphEdge({"g"}, "e1", {}, {"Knows"}, "Knows", "n1", "n2"));
  const GraphPathType* path_type = test_values::MakeGraphPathType(
      node_with_double.type()->AsGraphElement(), edge.type()->AsGraphElement());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value path_with_double,
                       Value::MakeGraphPath(path_type, {node_with_double}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value path_with_int,
                       Value::MakeGraphPath(path_type, {node_with_int}));
  EXPECT_TRUE(HasFloatingPoint(path_with_double));
  EXPECT_FALSE(HasFloatingPoint(path_with_int));
}

TEST(DeterminismTest, CastHasPotentialNondeterminismScalars) {
  EXPECT_TRUE(
      CastHasPotentialNondeterminism(types::DoubleType(), types::StringType()));
  EXPECT_TRUE(
      CastHasPotentialNondeterminism(types::FloatType(), types::JsonType()));
  EXPECT_TRUE(CastHasPotentialNondeterminism(types::GeographyType(),
                                             types::StringType()));

  EXPECT_FALSE(
      CastHasPotentialNondeterminism(types::DoubleType(), types::DoubleType()));
  EXPECT_FALSE(
      CastHasPotentialNondeterminism(types::DoubleType(), types::FloatType()));
  EXPECT_FALSE(
      CastHasPotentialNondeterminism(types::Int64Type(), types::StringType()));
  EXPECT_FALSE(CastHasPotentialNondeterminism(types::DoubleType(),
                                              types::VariantType()));
}

TEST(DeterminismTest, CastHasPotentialNondeterminismComposites) {
  EXPECT_TRUE(CastHasPotentialNondeterminism(types::DoubleArrayType(),
                                             types::StringArrayType()));
  EXPECT_FALSE(CastHasPotentialNondeterminism(types::DoubleArrayType(),
                                              types::DoubleArrayType()));

  // Pairwise component checking detects DOUBLE -> STRING even when the output
  // struct also contains a DOUBLE in another field.
  const StructType* double_string_struct =
      MakeStructType({{"a", types::DoubleType()}, {"b", types::StringType()}});
  const StructType* string_double_struct =
      MakeStructType({{"a", types::StringType()}, {"b", types::DoubleType()}});
  EXPECT_TRUE(CastHasPotentialNondeterminism(double_string_struct,
                                             string_double_struct));

  EXPECT_FALSE(CastHasPotentialNondeterminism(MakeRangeType(types::DateType()),
                                              types::StringType()));
}

TEST(DeterminismTest, CastHasPotentialNondeterminismComponentMismatchToJson) {
  EXPECT_FALSE(CastHasPotentialNondeterminism(types::DoubleArrayType(),
                                              types::JsonType()));
  const StructType* double_struct =
      MakeStructType({{"a", types::DoubleType()}});
  EXPECT_FALSE(
      CastHasPotentialNondeterminism(double_struct, types::JsonType()));
  const StructType* int_struct = MakeStructType({{"a", types::Int64Type()}});
  EXPECT_FALSE(CastHasPotentialNondeterminism(int_struct, types::JsonType()));
}

TEST(DeterminismTest, HasNonDeterministicArrayCastToJsonNullAndSameType) {
  Value unordered_array = InternalValue::ArrayNotChecked(
      types::Int64ArrayType(), InternalValue::kIgnoresOrder,
      {Int64(1), Int64(2)});
  EXPECT_FALSE(HasNonDeterministicArrayCastToJson(Null(types::Int64ArrayType()),
                                                  types::JsonType()));
  EXPECT_FALSE(HasNonDeterministicArrayCastToJson(unordered_array,
                                                  types::Int64ArrayType()));
}

TEST(DeterminismTest, HasNonDeterministicArrayCastToJsonArraysAndContainers) {
  Value ordered_array = Int64Array({1, 2});
  Value unordered_array = InternalValue::ArrayNotChecked(
      types::Int64ArrayType(), InternalValue::kIgnoresOrder,
      {Int64(1), Int64(2)});
  EXPECT_FALSE(
      HasNonDeterministicArrayCastToJson(ordered_array, types::JsonType()));
  EXPECT_TRUE(
      HasNonDeterministicArrayCastToJson(unordered_array, types::JsonType()));

  const StructType* struct_array_type =
      MakeStructType({{"a", types::Int64ArrayType()}});
  const StructType* struct_json_type =
      MakeStructType({{"a", types::JsonType()}});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value ordered_struct,
                       Value::MakeStruct(struct_array_type, {ordered_array}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value unordered_struct,
                       Value::MakeStruct(struct_array_type, {unordered_array}));
  EXPECT_FALSE(
      HasNonDeterministicArrayCastToJson(ordered_struct, struct_json_type));
  EXPECT_TRUE(
      HasNonDeterministicArrayCastToJson(unordered_struct, struct_json_type));

  const ArrayType* array_struct_array_type = MakeArrayType(struct_array_type);
  const ArrayType* array_struct_json_type = MakeArrayType(struct_json_type);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_of_ordered_struct,
      Value::MakeArray(array_struct_array_type, {ordered_struct}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value array_of_unordered_struct,
      Value::MakeArray(array_struct_array_type, {unordered_struct}));
  EXPECT_FALSE(HasNonDeterministicArrayCastToJson(array_of_ordered_struct,
                                                  array_struct_json_type));
  EXPECT_TRUE(HasNonDeterministicArrayCastToJson(array_of_unordered_struct,
                                                 array_struct_json_type));
}

TEST(DeterminismTest, HasNonDeterministicArrayCastToJsonHandlesVariant) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* map_int_variant_type,
                       MakeMapType(types::Int64Type(), types::VariantType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* map_int_json_type,
                       MakeMapType(types::Int64Type(), types::JsonType()));
  Value ordered_array = Int64Array({1, 2});
  Value unordered_array = InternalValue::ArrayNotChecked(
      types::Int64ArrayType(), InternalValue::kIgnoresOrder,
      {Int64(1), Int64(2)});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value ordered_map,
      Value::MakeMap(map_int_variant_type,
                     {{Int64(1), test_values::Variant(ordered_array)}}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value unordered_map,
      Value::MakeMap(map_int_variant_type,
                     {{Int64(1), test_values::Variant(unordered_array)}}));

  EXPECT_FALSE(HasNonDeterministicArrayCastToJson(
      test_values::Variant(ordered_array), types::JsonType()));
  EXPECT_TRUE(HasNonDeterministicArrayCastToJson(
      test_values::Variant(unordered_array), types::JsonType()));
  EXPECT_FALSE(
      HasNonDeterministicArrayCastToJson(ordered_map, map_int_json_type));
  EXPECT_TRUE(
      HasNonDeterministicArrayCastToJson(unordered_map, map_int_json_type));
}

TEST(DeterminismTest, HasFloatingPointValueDeeplyNestedVariant) {
  Value current = test_values::Variant(Value::Double(1.5));
  for (int i = 0; i < 5000; ++i) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        Value arr, Value::MakeArray(types::VariantArrayType(), {current}));
    current = test_values::Variant(arr);
  }
  EXPECT_TRUE(HasFloatingPoint(current));
}

}  // namespace
}  // namespace googlesql

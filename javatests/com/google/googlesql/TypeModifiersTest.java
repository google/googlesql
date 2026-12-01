/*
 * Copyright 2019 Google LLC
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 */

package com.google.googlesql;

import static com.google.common.truth.Truth.assertThat;

import com.google.common.testing.EqualsTester;
import com.google.googlesql.GoogleSQLCollation.CollationProto;
import com.google.googlesql.GoogleSQLTypeModifiers.TypeModifiersProto;
import com.google.googlesql.GoogleSQLTypeParameters.StringTypeParametersProto;

import org.junit.Test;
import org.junit.runner.RunWith;
import org.junit.runners.JUnit4;

/** Unit tests for {@link TypeModifiers}. */
@RunWith(JUnit4.class)

public final class TypeModifiersTest {

  @Test
  public void testEmptyTypeModifiers() {
    TypeModifiers typeModifiers = new TypeModifiers();
    assertThat(typeModifiers.isEmpty()).isTrue();
    assertThat(typeModifiers.debugString()).isEqualTo("null");
  }

  @Test
  public void testNonCanonicalEmptyCollationNormalized() {
    CollationProto emptyNameCollation = CollationProto.newBuilder().setCollationName("").build();
    CollationProto emptyChildCollation =
        CollationProto.newBuilder().addChildList(emptyNameCollation).build();

    TypeModifiers fromEmptyName = new TypeModifiers(new TypeParameters(), emptyNameCollation);
    TypeModifiers fromEmptyChild = new TypeModifiers(new TypeParameters(), emptyChildCollation);
    TypeModifiers defaultEmpty = new TypeModifiers();

    assertThat(fromEmptyName.isEmpty()).isTrue();
    assertThat(fromEmptyChild.isEmpty()).isTrue();
    assertThat(fromEmptyName).isEqualTo(defaultEmpty);
    assertThat(fromEmptyChild).isEqualTo(defaultEmpty);
    assertThat(fromEmptyName.hashCode()).isEqualTo(defaultEmpty.hashCode());
    assertThat(fromEmptyName.getCollation()).isEqualTo(CollationProto.getDefaultInstance());
  }

  @Test
  public void testTypeModifiersWithTypeParameters() {
    StringTypeParametersProto stringProto =
        StringTypeParametersProto.newBuilder().setMaxLength(10).build();
    TypeParameters typeParameters = new TypeParameters(stringProto);
    TypeModifiers typeModifiers =
        new TypeModifiers(typeParameters, CollationProto.getDefaultInstance());

    assertThat(typeModifiers.isEmpty()).isFalse();
    assertThat(typeModifiers.debugString()).isEqualTo("type_parameters:(max_length=10)");
  }

  @Test
  public void testTypeModifiersWithCollation() {
    CollationProto collationProto = CollationProto.newBuilder().setCollationName("und:ci").build();
    TypeModifiers typeModifiers = new TypeModifiers(new TypeParameters(), collationProto);

    assertThat(typeModifiers.isEmpty()).isFalse();
    assertThat(typeModifiers.debugString()).isEqualTo("collation:und:ci");
  }

  @Test
  public void testTypeModifiersWithTypeParametersAndCollation() {
    StringTypeParametersProto stringProto =
        StringTypeParametersProto.newBuilder().setMaxLength(10).build();
    TypeParameters typeParameters = new TypeParameters(stringProto);
    CollationProto collationProto = CollationProto.newBuilder().setCollationName("und:ci").build();
    TypeModifiers typeModifiers = new TypeModifiers(typeParameters, collationProto);

    assertThat(typeModifiers.isEmpty()).isFalse();
    assertThat(typeModifiers.debugString())
        .isEqualTo("type_parameters:(max_length=10), collation:und:ci");
  }

  @Test
  public void testNestedCollationDebugString() {
    CollationProto child1 = CollationProto.newBuilder().setCollationName("und:ci").build();
    CollationProto child2 = CollationProto.getDefaultInstance();
    CollationProto parent =
        CollationProto.newBuilder()
            .setCollationName("binary")
            .addChildList(child1)
            .addChildList(child2)
            .build();
    TypeModifiers typeModifiers = new TypeModifiers(new TypeParameters(), parent);

    assertThat(typeModifiers.debugString()).isEqualTo("collation:binary[und:ci,_]");
  }

  @Test
  public void testEqualsAndHashCode() {
    StringTypeParametersProto stringProto =
        StringTypeParametersProto.newBuilder().setMaxLength(10).build();
    TypeParameters typeParameters1 = new TypeParameters(stringProto);
    TypeParameters typeParameters2 = new TypeParameters(stringProto);
    CollationProto collationProto1 = CollationProto.newBuilder().setCollationName("und:ci").build();
    CollationProto collationProto2 = CollationProto.newBuilder().setCollationName("und:ci").build();

    TypeModifiers mod1 = new TypeModifiers(typeParameters1, collationProto1);
    TypeModifiers mod2 = new TypeModifiers(typeParameters2, collationProto2);
    TypeModifiers emptyMod1 = new TypeModifiers();
    TypeModifiers emptyMod2 = new TypeModifiers();

    new EqualsTester()
        .addEqualityGroup(mod1, mod2)
        .addEqualityGroup(emptyMod1, emptyMod2)
        .addEqualityGroup(new TypeModifiers(typeParameters1, CollationProto.getDefaultInstance()))
        .addEqualityGroup(new TypeModifiers(new TypeParameters(), collationProto1))
        .testEquals();
  }

  @Test
  public void testSerializeDeserialize() {
    StringTypeParametersProto stringProto =
        StringTypeParametersProto.newBuilder().setMaxLength(10).build();
    TypeParameters typeParameters = new TypeParameters(stringProto);
    CollationProto collationProto = CollationProto.newBuilder().setCollationName("und:ci").build();
    TypeModifiers typeModifiers = new TypeModifiers(typeParameters, collationProto);

    TypeModifiersProto proto = typeModifiers.serialize();
    TypeModifiers deserialized = TypeModifiers.deserialize(proto);

    assertThat(deserialized.isEmpty()).isFalse();
    assertThat(deserialized.debugString()).isEqualTo(typeModifiers.debugString());
    assertThat(deserialized).isEqualTo(typeModifiers);
  }
}

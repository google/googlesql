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

import com.google.common.base.Preconditions;
import com.google.googlesql.GoogleSQLCollation.CollationProto;
import com.google.googlesql.GoogleSQLTypeModifiers.TypeModifiersProto;
import java.io.Serializable;
import java.util.Objects;

/** Type modifiers for googlesql types, supporting TypeParameters and Collation. */
public final class TypeModifiers implements Serializable {
  private final TypeParameters typeParameters;
  private final CollationProto collation;

  /** Constructs an empty TypeModifiers. */
  public TypeModifiers() {
    this(new TypeParameters(), CollationProto.getDefaultInstance());
  }

  /** Constructs TypeModifiers with the specified type parameters and collation. */
  public TypeModifiers(TypeParameters typeParameters, CollationProto collation) {
    this.typeParameters = Preconditions.checkNotNull(typeParameters);
    this.collation = normalizeCollation(Preconditions.checkNotNull(collation));
  }

  /** Returns the type parameters. */
  public TypeParameters getTypeParameters() {
    return typeParameters;
  }

  /** Returns the collation proto. */
  public CollationProto getCollation() {
    return collation;
  }

  /** Returns true if both type parameters and collation are empty. */
  public boolean isEmpty() {
    return typeParameters.isEmpty() && isCollationEmpty(collation);
  }

  /** Serializes this TypeModifiers into a TypeModifiersProto. */
  public TypeModifiersProto serialize() {
    return TypeModifiersProto.newBuilder()
        .setTypeParameters(this.typeParameters.serialize())
        .setCollation(this.collation)
        .build();
  }

  /** Deserializes a TypeModifiersProto into a TypeModifiers object. */
  public static TypeModifiers deserialize(TypeModifiersProto proto) {
    Preconditions.checkNotNull(proto);
    TypeParameters typeParameters = new TypeParameters();
    CollationProto collation = CollationProto.getDefaultInstance();
    if (proto.hasTypeParameters()) {
      typeParameters = TypeParameters.deserialize(proto.getTypeParameters());
    }
    if (proto.hasCollation()) {
      collation = proto.getCollation();
    }
    return new TypeModifiers(typeParameters, collation);
  }

  /** Returns the debug string for this TypeModifiers. */
  public String debugString() {
    if (isEmpty()) {
      return "null";
    }
    StringBuilder sb = new StringBuilder();
    if (!typeParameters.isEmpty()) {
      sb.append("type_parameters:").append(typeParameters.debugString());
    }
    if (!isCollationEmpty(collation)) {
      if (sb.length() > 0) {
        sb.append(", ");
      }
      sb.append("collation:").append(collationDebugString(collation));
    }
    return sb.toString();
  }

  @Override
  public String toString() {
    return debugString();
  }

  @Override
  // The open-source build targets Java 11, which doesn't support pattern matching for instanceof.
  @SuppressWarnings("PatternMatchingInstanceof")
  public boolean equals(Object o) {
    if (this == o) {
      return true;
    }
    if (!(o instanceof TypeModifiers)) {
      return false;
    }
    TypeModifiers that = (TypeModifiers) o;
    return Objects.equals(typeParameters, that.typeParameters)
        && Objects.equals(collation, that.collation);
  }

  @Override
  public int hashCode() {
    return Objects.hash(typeParameters, collation);
  }

  /**
   * Normalizes a {@link CollationProto} so any empty collation (or empty subtree) is canonicalized
   * to {@link CollationProto#getDefaultInstance()}.
   */
  private static CollationProto normalizeCollation(CollationProto proto) {
    if (isCollationEmpty(proto)) {
      return CollationProto.getDefaultInstance();
    }
    CollationProto.Builder builder = CollationProto.newBuilder();
    if (!proto.getCollationName().isEmpty()) {
      builder.setCollationName(proto.getCollationName());
    }
    for (CollationProto child : proto.getChildListList()) {
      builder.addChildList(normalizeCollation(child));
    }
    return builder.build();
  }

  /** Checks if the collation proto is empty. */
  private static boolean isCollationEmpty(CollationProto proto) {
    if (proto.hasCollationName() && !proto.getCollationName().isEmpty()) {
      return false;
    }
    for (CollationProto child : proto.getChildListList()) {
      if (!isCollationEmpty(child)) {
        return false;
      }
    }
    return true;
  }

  /** Formats the collation proto for debug output. */
  private static String collationDebugString(CollationProto proto) {
    if (proto.getChildListCount() == 0) {
      String name = proto.getCollationName();
      return name.isEmpty() ? "_" : name;
    }
    StringBuilder sb = new StringBuilder();
    sb.append(proto.getCollationName()).append("[");
    for (int i = 0; i < proto.getChildListCount(); i++) {
      if (i > 0) {
        sb.append(",");
      }
      sb.append(collationDebugString(proto.getChildList(i)));
    }
    sb.append("]");
    return sb.toString();
  }
}

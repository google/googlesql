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

#include "googlesql/public/graph_dml_parse_util.h"

#include <vector>

#include "googlesql/parser/ast_node_kind.h"
#include "googlesql/parser/parse_tree.h"

namespace googlesql {

bool HasGraphDml(const ASTNode* root) {
  if (root == nullptr) {
    return false;
  }

  // Traverse iteratively to avoid exhausting limited thread stacks on deeply
  // nested parse trees.
  std::vector<const ASTNode*> stack = {root};
  while (!stack.empty()) {
    const ASTNode* node = stack.back();
    stack.pop_back();
    if (node == nullptr) {
      continue;
    }
    switch (node->node_kind()) {
      case AST_GQL_INSERT:
      case AST_GQL_SET:
      case AST_GQL_REMOVE:
      case AST_GQL_DELETE:
        return true;
      default:
        break;
    }
    for (int i = 0; i < node->num_children(); ++i) {
      stack.push_back(node->child(i));
    }
  }
  return false;
}

}  // namespace googlesql

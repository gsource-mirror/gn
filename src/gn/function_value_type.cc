// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gn/err.h"
#include "gn/functions.h"
#include "gn/parse_tree.h"
#include "gn/scope.h"
#include "gn/value.h"

namespace functions {

Value RunValueType(Scope* scope,
                   const FunctionCallNode* function,
                   const ListNode* args_list,
                   Err* err) {
  const ParseNode* arg = nullptr;
  for (const auto& cur : args_list->contents()) {
    if (cur->AsBlockComment())
      continue;
    if (arg) {
      *err = Err(function->function(), "Expecting exactly one argument.");
      return Value();
    }
    arg = cur.get();
  }
  if (!arg) {
    *err = Err(function->function(), "Expecting exactly one argument.");
    return Value();
  }

  const Value* value = nullptr;
  Value evaluated;
  if (const IdentifierNode* identifier = arg->AsIdentifier()) {
    // Avoid copying a potentially large list or scope just to inspect its type.
    const Scope* found_in_scope = nullptr;
    value = scope->GetValueWithScope(identifier->value().value(), true,
                                     &found_in_scope);
    if (!value) {
      *err = identifier->MakeErrorDescribing("Undefined identifier");
      return Value();
    }
    if (!EnsureNotReadingFromSameDeclareArgs(identifier, scope, found_in_scope,
                                             err)) {
      return Value();
    }
  } else {
    evaluated = arg->Execute(scope, err);
    if (err->has_error())
      return Value();
    value = &evaluated;
  }

  if (value->type() == Value::NONE) {
    *err = arg->MakeErrorDescribing("This does not evaluate to a value.",
                                    "I can't do something with nothing.");
    return Value();
  }

  return Value(function, Value::DescribeType(value->type()));
}

const char kValueType[] = "value_type";
const char kValueType_HelpShort[] =
    "value_type: Returns a string describing the type of a value.";
const char kValueType_Help[] =
    R"(value_type: Returns a string describing the type of a value.

  value_type(value)

  Returns the type name of the given value as a string. Possible return
  values are:
    "boolean"
    "integer"
    "string"
    "list"
    "scope"

Examples

  value_type(true)      # "boolean"
  value_type(42)        # "integer"
  value_type("hello")   # "string"
  value_type([ 1, 2 ])  # "list"
  value_type({ a = 1 }) # "scope"

  # Distinguishing a simple string from a detailed scope argument:
  if (value_type(invoker.config) == "string") {
    config_name = invoker.config
  } else if (value_type(invoker.config) == "scope") {
    config = invoker.config
    config_name = config.name
  } else {
    assert(false, "config must be a string or a scope")
  }
)";

}  // namespace functions

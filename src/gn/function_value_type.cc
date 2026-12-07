// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <string>
#include <string_view>
#include <utility>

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
    if (!value)
      return Value(function, "undefined");
    if (!EnsureNotReadingFromSameDeclareArgs(identifier, scope, found_in_scope,
                                             err)) {
      return Value();
    }
  } else if (const AccessorNode* accessor = arg->AsAccessor()) {
    const Scope* found_in_scope = nullptr;
    const Value* base = scope->GetValueWithScope(accessor->base().value(), true,
                                                 &found_in_scope);
    if (!base) {
      *err = Err(accessor->base(), "Undefined identifier.");
      return Value();
    }
    if (!EnsureNotReadingFromSameDeclareArgs(accessor, scope, found_in_scope,
                                             err)) {
      return Value();
    }
    if (accessor->member() ||
        (accessor->subscript() && base->type() == Value::SCOPE)) {
      std::string key_storage;
      std::string_view member_name;
      if (accessor->member()) {
        if (!base->VerifyTypeIs(Value::SCOPE, err))
          return Value();
        member_name = accessor->member()->value().value();
      } else {
        Value key_value = accessor->subscript()->Execute(scope, err);
        if (err->has_error())
          return Value();
        if (!key_value.VerifyTypeIs(Value::STRING, err))
          return Value();
        key_storage = std::move(key_value.string_value());
        member_name = key_storage;
      }

      // If the base scope is mutable, mark the accessed member as used to match
      // normal scope access. Pointer equality ensures a programmatic provider
      // shadowing a mutable variable is not bypassed.
      Value* mutable_base = scope->GetMutableValue(accessor->base().value(),
                                                   Scope::SEARCH_NESTED, false);
      if (mutable_base == base) {
        value = mutable_base->scope_value()->GetValue(member_name, true);
      } else {
        value = base->scope_value()->GetValue(member_name);
      }
      if (!value)
        return Value(function, "undefined");
    } else {
      evaluated = arg->Execute(scope, err);
      if (err->has_error())
        return Value();
      value = &evaluated;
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
    "undefined"

  If the argument is an undefined identifier, or an undefined member of a
  defined scope (via dot or string subscript access), returns "undefined"
  rather than raising an error. It is still an error if the base of a scope
  member access is undefined or is not a scope.

Examples

  value_type(true)          # "boolean"
  value_type(42)            # "integer"
  value_type("hello")       # "string"
  value_type([ 1, 2 ])      # "list"
  value_type({ a = 1 })     # "scope"
  value_type(undefined_var) # "undefined"

  # Distinguishing an optional string or scope argument:
  if (value_type(invoker.config) == "string") {
    config_name = invoker.config
  } else if (value_type(invoker.config) == "scope") {
    config = invoker.config
    config_name = config.name
  } else if (value_type(invoker.config) == "undefined") {
    config_name = "default"
  } else {
    assert(false, "config must be a string or a scope")
  }
)";

}  // namespace functions

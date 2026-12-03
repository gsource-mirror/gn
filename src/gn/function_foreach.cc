// Copyright (c) 2013 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <string_view>
#include <vector>

#include "gn/err.h"
#include "gn/functions.h"
#include "gn/parse_tree.h"
#include "gn/scope.h"

namespace functions {

const char kForEach[] = "foreach";
const char kForEach_HelpShort[] =
    "foreach: Iterate over a list or range of integers.";
const char kForEach_Help[] =
    R"(foreach: Iterate over a list or range of integers.

    foreach(<loop_var>, <list_or_count>) {
      <loop contents>
    }

  When the second argument is a list, executes the loop contents block over
  each item in the list, assigning <loop_var> to each item in sequence. The
  <loop_var> will be a copy so assigning to it will not mutate the list. The
  loop will iterate over a copy of the list so mutating it inside the loop will
  not affect iteration.

  When the second argument is a non-negative integer, executes the loop
  contents block that many times, assigning <loop_var> to 0, 1, ..., count - 1
  in sequence.

  The block does not introduce a new scope, so that variable assignments inside
  the loop will be visible once the loop terminates.

  The loop variable will temporarily shadow any existing variables with the
  same name for the duration of the loop. After the loop terminates the loop
  variable will no longer be in scope, and the previous value (if any) will be
  restored.

Examples

  mylist = [ "a", "b", "c" ]
  foreach(i, mylist) {
    print(i)
  }

  Prints:
  a
  b
  c

  foreach(i, 3) {
    print(i)
  }

  Prints:
  0
  1
  2
)";

Value RunForEach(Scope* scope,
                 const FunctionCallNode* function,
                 const ListNode* args_list,
                 Err* err) {
  const auto& args_vector = args_list->contents();
  if (args_vector.size() != 2) {
    *err = Err(function, "Wrong number of arguments to foreach().",
               "Expecting exactly two.");
    return Value();
  }

  // Extract the loop variable.
  const IdentifierNode* identifier = args_vector[0]->AsIdentifier();
  if (!identifier) {
    *err =
        Err(args_vector[0].get(), "Expected an identifier for the loop var.");
    return Value();
  }
  std::string_view loop_var(identifier->value().value());

  // Extract the list or integer to iterate over. Always copy in case the code
  // changes the variable inside the loop.
  const Value iterable_value = args_vector[1]->Execute(scope, err);
  if (err->has_error())
    return Value();
  if (iterable_value.type() != Value::LIST &&
      iterable_value.type() != Value::INTEGER) {
    *err = Err(args_vector[1].get(), "This is not a list or an integer.",
               std::string("Instead I see a ") +
                   Value::DescribeType(iterable_value.type()) + " = " +
                   iterable_value.ToString(true));
    return Value();
  }
  if (iterable_value.type() == Value::INTEGER &&
      iterable_value.int_value() < 0) {
    *err = Err(args_vector[1].get(), "Negative loop count.",
               "You gave me " + iterable_value.ToString(true) + ".");
    return Value();
  }

  // Block to execute.
  const BlockNode* block = function->block();
  if (!block) {
    *err = Err(function, "Expected { after foreach.");
    return Value();
  }

  // If the loop variable was previously defined in this scope, save it so we
  // can put it back after the loop is done.
  const Value* old_loop_value_ptr = scope->GetValue(loop_var);
  Value old_loop_value;
  if (old_loop_value_ptr)
    old_loop_value = *old_loop_value_ptr;

  const std::vector<Value>* list = iterable_value.type() == Value::LIST
                                       ? &iterable_value.list_value()
                                       : nullptr;
  int64_t count =
      list ? static_cast<int64_t>(list->size()) : iterable_value.int_value();
  for (int64_t i = 0; i < count; ++i) {
    scope->SetValue(loop_var,
                    list ? (*list)[static_cast<size_t>(i)] : Value(function, i),
                    function);
    block->Execute(scope, err);
    if (err->has_error())
      return Value();
  }

  // Put back loop var.
  if (old_loop_value_ptr) {
    // Put back old value. Use the copy we made, rather than use the pointer,
    // which will probably point to the new value now in the scope.
    scope->SetValue(loop_var, std::move(old_loop_value),
                    old_loop_value.origin());
  } else {
    // Loop variable was undefined before loop, delete it.
    scope->RemoveIdentifier(loop_var);
  }

  return Value();
}

}  // namespace functions

// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gn/err.h"
#include "gn/functions.h"
#include "gn/parse_tree.h"
#include "gn/scope.h"
#include "gn/value.h"

namespace functions {

namespace {

using ScopeEntryList = std::vector<std::pair<std::string_view, const Value*>>;

// Extracts a single scope argument and returns its direct entries sorted
// lexicographically by key. `evaluated_storage` keeps any temporary evaluated
// scope alive for the lifetime of the returned value pointers.
bool GetSortedScopeEntries(Scope* scope,
                           const FunctionCallNode* function,
                           const ListNode* args_list,
                           bool mark_members_used,
                           Value* evaluated_storage,
                           ScopeEntryList* entries,
                           Err* err) {
  const ParseNode* arg = nullptr;
  for (const auto& cur : args_list->contents()) {
    if (cur->AsBlockComment())
      continue;
    if (arg) {
      *err = Err(function->function(), "Expecting exactly one argument.");
      return false;
    }
    arg = cur.get();
  }
  if (!arg) {
    *err = Err(function->function(), "Expecting exactly one argument.");
    return false;
  }

  const Value* value = nullptr;
  Value* mutable_value = nullptr;
  if (const IdentifierNode* identifier = arg->AsIdentifier()) {
    // Avoid copying a potentially large scope just to inspect it, and allow
    // marking its members as used when mutable (e.g., invoker in a template).
    const Scope* found_in_scope = nullptr;
    value = scope->GetValueWithScope(identifier->value().value(), true,
                                     &found_in_scope);
    if (!value) {
      *err = identifier->MakeErrorDescribing("Undefined identifier");
      return false;
    }
    if (!EnsureNotReadingFromSameDeclareArgs(identifier, scope, found_in_scope,
                                             err)) {
      return false;
    }
    if (mark_members_used && found_in_scope) {
      mutable_value = scope->GetMutableValue(identifier->value().value(),
                                             Scope::SEARCH_NESTED, false);
    }
  } else {
    *evaluated_storage = arg->Execute(scope, err);
    if (err->has_error())
      return false;
    value = evaluated_storage;
  }

  if (value->type() == Value::NONE) {
    *err = arg->MakeErrorDescribing("This does not evaluate to a value.",
                                    "I can't do something with nothing.");
    return false;
  }
  if (!value->VerifyTypeIs(Value::SCOPE, err)) {
    *err = Err(arg, err->message(), err->help_text());
    return false;
  }

  if (mark_members_used && mutable_value == value) {
    mutable_value->scope_value()->MarkAllUsed();
  }

  for (auto [key, val] : value->scope_value()->GetCurrentScopeValues()) {
    entries->emplace_back(key, val);
  }
  std::sort(entries->begin(), entries->end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  return true;
}

}  // namespace

// scope_keys ------------------------------------------------------------------

Value RunScopeKeys(Scope* scope,
                   const FunctionCallNode* function,
                   const ListNode* args_list,
                   Err* err) {
  Value evaluated;
  ScopeEntryList entries;
  if (!GetSortedScopeEntries(scope, function, args_list,
                             /*mark_members_used=*/false, &evaluated, &entries,
                             err)) {
    return Value();
  }

  Value result(function, Value::LIST);
  std::vector<Value>& list = result.list_value();
  list.reserve(entries.size());
  for (const auto& [key, unused_val] : entries) {
    list.emplace_back(function, std::string(key));
  }
  return result;
}

const char kScopeKeys[] = "scope_keys";
const char kScopeKeys_HelpShort[] =
    "scope_keys: Returns a sorted list of a scope's variable names.";
const char kScopeKeys_Help[] =
    R"(scope_keys: Returns a sorted list of a scope's variable names.

  scope_keys(scope)

  Returns a list of strings containing the names of all variables defined
  directly in the given scope, sorted in lexicographical order. Variables
  inherited from enclosing scopes are not included.

  Enumerating keys does not mark the variables inside the scope as used.

Examples

  s = {
    b = 2
    a = 1
  }
  scope_keys(s)  # [ "a", "b" ]

  foreach(key, scope_keys(s)) {
    print("$key = ${s[key]}")
  }
)";

// scope_values ----------------------------------------------------------------

Value RunScopeValues(Scope* scope,
                     const FunctionCallNode* function,
                     const ListNode* args_list,
                     Err* err) {
  Value evaluated;
  ScopeEntryList entries;
  if (!GetSortedScopeEntries(scope, function, args_list,
                             /*mark_members_used=*/true, &evaluated, &entries,
                             err)) {
    return Value();
  }

  Value result(function, Value::LIST);
  std::vector<Value>& list = result.list_value();
  list.reserve(entries.size());
  for (const auto& [unused_key, val] : entries) {
    list.push_back(*val);
  }
  return result;
}

const char kScopeValues[] = "scope_values";
const char kScopeValues_HelpShort[] =
    "scope_values: Returns a list of a scope's variable values.";
const char kScopeValues_Help[] =
    R"(scope_values: Returns a list of a scope's variable values.

  scope_values(scope)

  Returns a list containing the values of all variables defined directly in
  the given scope, ordered lexicographically by their corresponding variable
  names (matching the order of scope_keys()). Variables inherited from
  enclosing scopes are not included.

  Reading all values marks the variables inside the scope as used.

Examples

  s = {
    b = 2
    a = "hello"
  }
  scope_values(s)  # [ "hello", 2 ]
)";

// scope_items -----------------------------------------------------------------

Value RunScopeItems(Scope* scope,
                    const FunctionCallNode* function,
                    const ListNode* args_list,
                    Err* err) {
  Value evaluated;
  ScopeEntryList entries;
  if (!GetSortedScopeEntries(scope, function, args_list,
                             /*mark_members_used=*/true, &evaluated, &entries,
                             err)) {
    return Value();
  }

  Value result(function, Value::LIST);
  std::vector<Value>& list = result.list_value();
  list.reserve(entries.size());
  for (const auto& [key, val] : entries) {
    auto item_scope = std::make_unique<Scope>(scope->settings());
    item_scope->SetValue("key", Value(function, std::string(key)), function);
    item_scope->SetValue("value", *val,
                         val->origin() ? val->origin() : function);
    list.emplace_back(function, std::move(item_scope));
  }
  return result;
}

const char kScopeItems[] = "scope_items";
const char kScopeItems_HelpShort[] =
    "scope_items: Returns a list of {key, value} scopes for a scope.";
const char kScopeItems_Help[] =
    R"(scope_items: Returns a list of {key, value} scopes for a scope.

  scope_items(scope)

  Returns a list of scopes representing all variables defined directly in the
  given scope, sorted lexicographically by variable name. Each element of the
  returned list is a scope with two members: "key" (a string) and "value" (the
  variable's value). Variables inherited from enclosing scopes are not
  included.

  Reading all items marks the variables inside the scope as used.

Examples

  s = {
    b = 2
    a = "hello"
  }
  scope_items(s)
  # [
  #   { key = "a"  value = "hello" },
  #   { key = "b"  value = 2 },
  # ]

  foreach(item, scope_items(s)) {
    print("${item.key} = ${item.value}")
  }
)";

}  // namespace functions

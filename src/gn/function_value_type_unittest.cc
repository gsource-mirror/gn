// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gn/functions.h"
#include "gn/test_with_scope.h"
#include "util/test/test.h"

TEST(ValueTypeTest, AllTypes) {
  TestWithScope setup;
  TestParseInput input(R"(
    b = true
    i = 42
    s = "hello"
    l = [ 1, 2 ]
    sc = {
      a = 1
    }
    print(value_type(false))
    print(value_type(b))
    print(value_type(0))
    print(value_type(i))
    print(value_type(""))
    print(value_type(s))
    print(value_type([]))
    print(value_type(l))
    print(value_type({}))
    print(value_type(sc))
    print(value_type(sc.a))
    print(value_type(sc["a"]))
    print(value_type(l[0]))
    print(value_type(undefined_var))
    print(value_type(sc.missing))
    print(value_type(sc["missing"]))
    print(value_type(sc[""]))
  )");
  ASSERT_FALSE(input.has_error());

  Err err;
  input.parsed()->Execute(setup.scope(), &err);
  ASSERT_SUCCESS(err);
  EXPECT_EQ(
      "boolean\n"
      "boolean\n"
      "integer\n"
      "integer\n"
      "string\n"
      "string\n"
      "list\n"
      "list\n"
      "scope\n"
      "scope\n"
      "integer\n"
      "integer\n"
      "integer\n"
      "undefined\n"
      "undefined\n"
      "undefined\n"
      "undefined\n",
      setup.print_output());
}

TEST(ValueTypeTest, UndefinedTemplateInvokerMember) {
  TestWithScope setup;
  TestParseInput input(R"(
    template("t") {
      not_needed([ "target_name" ])
      print(value_type(invoker.config))
      if (value_type(invoker.config) == "string") {
        print("str:" + invoker.config)
      } else if (value_type(invoker.config) == "scope") {
        config = invoker.config
        print("scope:" + config.name)
      } else if (value_type(invoker.config) == "undefined") {
        print("default")
      }
    }
    t("a") {
    }
    t("b") {
      config = "simple"
    }
    t("c") {
      config = {
        name = "detailed"
      }
    }
  )");
  ASSERT_FALSE(input.has_error());

  Err err;
  input.parsed()->Execute(setup.scope(), &err);
  ASSERT_SUCCESS(err);
  EXPECT_EQ(
      "undefined\n"
      "default\n"
      "string\n"
      "str:simple\n"
      "scope\n"
      "scope:detailed\n",
      setup.print_output());
}

TEST(ValueTypeTest, MarksVariableUsedButNotScopeMembers) {
  TestWithScope setup;
  TestParseInput input(R"(
    template("t") {
      not_needed([ "target_name" ])
      assert(value_type(invoker) == "scope")
    }
    t("foo") {
      unused_member = 1
    }
  )");
  ASSERT_FALSE(input.has_error());

  Err err;
  input.parsed()->Execute(setup.scope(), &err);
  // Checking value_type(invoker) should not mark invoker's members as used.
  ASSERT_TRUE(err.has_error());
  EXPECT_EQ("Assignment had no effect.", err.message());
  EXPECT_NE(std::string::npos, err.help_text().find("unused_member"));
}

TEST(ValueTypeTest, ScopeMemberDoesNotMarkNestedMembersUsed) {
  TestWithScope setup;
  TestParseInput input(R"(
    sc = {
      sub = {
        unused_nested = 1
      }
    }
    assert(value_type(sc.sub) == "scope")
  )");
  ASSERT_FALSE(input.has_error());

  Err err;
  input.parsed()->Execute(setup.scope(), &err);
  ASSERT_SUCCESS(err);

  const Value* sc = setup.scope()->GetValue("sc");
  ASSERT_TRUE(sc && sc->type() == Value::SCOPE);
  const Value* sub = sc->scope_value()->GetValue("sub");
  ASSERT_TRUE(sub && sub->type() == Value::SCOPE);
  EXPECT_FALSE(sub->scope_value()->CheckForUnusedVars(&err));
  ASSERT_TRUE(err.has_error());
  EXPECT_EQ("Assignment had no effect.", err.message());
  EXPECT_NE(std::string::npos, err.help_text().find("unused_nested"));
}

TEST(ValueTypeTest, BlockCommentInArgs) {
  TestWithScope setup;
  TestParseInput input(R"(
    print(value_type(
      # comment
      "abc"
    ))
  )");
  ASSERT_FALSE(input.has_error());

  Err err;
  input.parsed()->Execute(setup.scope(), &err);
  ASSERT_SUCCESS(err);
  EXPECT_EQ("string\n", setup.print_output());
}

TEST(ValueTypeTest, Errors) {
  auto run_expect_error = [](const char* code) {
    TestWithScope setup;
    TestParseInput input(code);
    ASSERT_FALSE(input.has_error());
    Err err;
    input.parsed()->Execute(setup.scope(), &err);
    EXPECT_TRUE(err.has_error()) << code;
  };

  // Wrong argument counts.
  run_expect_error("x = value_type()");
  run_expect_error("x = value_type(1, 2)");

  // Undefined base of member or subscript access.
  run_expect_error("x = value_type(undefined_scope.a)");
  run_expect_error("x = value_type(undefined_scope[\"a\"])");
  run_expect_error("x = value_type(undefined_list[0])");

  // Member access on non-scope, non-string subscript on scope, out-of-range
  // list index.
  run_expect_error("i = 1\nx = value_type(i.a)");
  run_expect_error("sc = {}\nx = value_type(sc[0])");
  run_expect_error("l = [ 1 ]\nx = value_type(l[5])");

  // Void expression.
  run_expect_error("x = value_type(print(\"hi\"))");

  // Unexpected block.
  run_expect_error("value_type(1) {}");

  // Reading variable from same declare_args block.
  run_expect_error(R"(
    declare_args() {
      a = 1
      b = value_type(a)
    }
  )");
  run_expect_error(R"(
    declare_args() {
      sc = {
        a = 1
      }
      b = value_type(sc.a)
    }
  )");
}

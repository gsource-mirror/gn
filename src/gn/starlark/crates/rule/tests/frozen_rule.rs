// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::collections::HashSet;

use attr::{Attr, LabelOrFile};
use rule::Rule;
use starlark::environment::FrozenModule;
use testutils::{Assert, FakeEvalContext, FakeTarget};
use types::{Label, OutputType, PackageRef};

fn new_assert() -> Assert {
    Assert::new_rule_assert()
}

#[test]
fn test_pure_rule_inheritance() {
    let mut assert = new_assert();
    let native = assert.load_module("//rules:native.scl");
    let pure = assert.load_module("//rules:pure.scl");

    let rule = |module: &FrozenModule, name: &str| {
        module.get(name).unwrap().by_ref(|v| {
            let r = v.downcast_ref::<Rule<'_, FakeEvalContext>>().unwrap();
            // Safety: The rule is kept alive for the lifetime of the test.
            unsafe {
                std::mem::transmute::<
                    &Rule<'_, FakeEvalContext>,
                    &'static Rule<'static, FakeEvalContext>,
                >(r)
            }
        })
    };

    assert.pass(
        r#"
load("//rules:pure.scl", "child_rule", "parent_rule")
load("//rules:native.scl", "custom_shared_library", "static_library")

custom_shared_library(
    name = "shared_library",
    mandatory = "mandatory_val",
    optional = "optional_val",
    unknown = "unknown",
)

static_library(
   name = "static_library",
   optional = "optional_val",
   unknown = "unknown"
)

parent_rule(
    name = "parent_defaulted",
    parent_only = "p",
)

child_rule(
    name = "child_defaulted",
    parent_only = "p",
    child_only = "c",
)

child_rule(
    name = "child_override",
    parent_only = "parent_val",
    child_only = "child_val",
    override = "//:custom_val",
)
"#,
    );

    let assert_cxx_attrs = |target: &FakeTarget, extra: &[(&str, &str)]| {
        assert_eq!(target.cxx_attrs.len(), 1 + extra.len());
        assert_eq!(
            target.cxx_attrs.get("visibility").map(|v| v.to_repr()),
            Some("[\":*\"]".to_owned())
        );
        for (k, v) in extra {
            assert_eq!(
                target.cxx_attrs.get(*k).map(|v| v.to_repr()),
                Some((*v).to_owned())
            );
        }
        target.cxx_attrs.clone()
    };

    let context = assert.context();
    let load = |name: &str| {
        let label = Label::new(PackageRef::root().to_owned(), name.to_owned());
        context
            .session
            .get_target(label.as_ref(), context.session.default_toolchain.as_ref())
    };

    let shared_library = load("shared_library");
    assert_eq!(
        *shared_library,
        FakeTarget {
            attrs: vec![
                Attr::String("optional_val".to_owned()),
                Attr::String("mandatory_val".to_owned()),
            ],
            output_type: Some(OutputType::SharedLibrary),
            rule: rule(&native, "custom_shared_library"),
            cxx_attrs: assert_cxx_attrs(&shared_library, &[("unknown", "\"unknown\"")]),
            ..FakeTarget::empty(&context.session, PackageRef::root(), "shared_library")
        }
    );

    let static_library = load("static_library");
    assert_eq!(
        *static_library,
        FakeTarget {
            attrs: vec![Attr::String("optional_val".to_owned())],
            output_type: Some(OutputType::StaticLibrary),
            rule: rule(&native, "static_library"),
            cxx_attrs: assert_cxx_attrs(&static_library, &[("unknown", "\"unknown\"")]),
            ..FakeTarget::empty(&context.session, PackageRef::root(), "static_library")
        }
    );

    let parent_defaulted = load("parent_defaulted");
    assert_eq!(
        *parent_defaulted,
        FakeTarget {
            attrs: vec![
                Attr::String("p".to_owned()),
                Attr::Label(Some(LabelOrFile::Label(Label::new(
                    PackageRef::root().to_owned(),
                    "parent".to_owned()
                )))),
            ],
            rule: rule(&pure, "parent_rule"),
            dependencies: HashSet::from([(
                Label::new(PackageRef::root().to_owned(), "parent".to_owned()),
                context.session.default_toolchain.clone(),
            )]),
            cxx_attrs: assert_cxx_attrs(&parent_defaulted, &[]),
            ..FakeTarget::empty(&context.session, PackageRef::root(), "parent_defaulted")
        }
    );

    let child_defaulted = load("child_defaulted");
    assert_eq!(
        *child_defaulted,
        FakeTarget {
            attrs: vec![
                Attr::String("p".to_owned()),
                Attr::Label(Some(LabelOrFile::Label(Label::new(
                    PackageRef::root().to_owned(),
                    "child".to_owned()
                )))),
                Attr::String("c".to_owned()),
            ],
            rule: rule(&pure, "child_rule"),
            dependencies: HashSet::from([(
                Label::new(PackageRef::root().to_owned(), "child".to_owned()),
                context.session.default_toolchain.clone(),
            )]),
            cxx_attrs: assert_cxx_attrs(&child_defaulted, &[]),
            ..FakeTarget::empty(&context.session, PackageRef::root(), "child_defaulted")
        }
    );

    let child_override = load("child_override");
    assert_eq!(
        *child_override,
        FakeTarget {
            attrs: vec![
                Attr::String("parent_val".to_owned()),
                Attr::Label(Some(LabelOrFile::Label(Label::new(
                    PackageRef::root().to_owned(),
                    "custom_val".to_owned()
                )))),
                Attr::String("child_val".to_owned()),
            ],
            rule: rule(&pure, "child_rule"),
            dependencies: HashSet::from([(
                Label::new(PackageRef::root().to_owned(), "custom_val".to_owned()),
                context.session.default_toolchain.clone(),
            )]),
            cxx_attrs: assert_cxx_attrs(&child_override, &[]),
            ..FakeTarget::empty(&context.session, PackageRef::root(), "child_override")
        }
    );
}

// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use attr::{TargetAttrExt, traits::EvalContextAttrExt};
use starlark::{
    environment::{FrozenModule, Module},
    values::{FrozenHeapName, OwnedFrozen, ValueTyped},
};
use strum::IntoEnumIterator as _;

use crate::{OutputType, Rule};

/// Registers and returns all built-in rules (including those with `!is_creatable()`)
/// as a frozen module.
pub fn register_builtin_rules<C: EvalContextAttrExt + crate::CtxMethods>() -> FrozenModule
where
    <C::Session as types::Session>::TargetRef: TargetAttrExt,
{
    Module::with_temp_heap(|module| {
        module.frozen_heap(|heap, edge| {
            for output_type in OutputType::iter() {
                let name = output_type.to_string();
                let rule = Rule::<C>::new_builtin(output_type, &heap);
                let frozen_value = heap.alloc(rule);
                module.set(&name, edge.rebrand(frozen_value.to_value()));
            }
        });

        module
            .freeze_named(FrozenHeapName::user("//builtins:internal_rules"))
            .unwrap()
    })
}

/// Returns a `//builtins:rules.scl` frozen module containing only the rules from
/// `all_rules` with `is_creatable()`.
/// Usage:
/// load("//builtins:rules.scl", "static_library")
///
/// static_library(
///   name = "foo",
///   sources = [...],
///   ...
/// )
pub fn public_builtin_rules(all_rules: &FrozenModule) -> FrozenModule {
    Module::with_temp_heap(|module| {
        for output_type in OutputType::iter().filter(|t| t.is_creatable()) {
            let name = output_type.to_string();
            module.set(
                &name,
                all_rules
                    .get_option_ref(&name)
                    .unwrap()
                    .unwrap()
                    .add_to_heap(module.heap()),
            );
        }

        module
            .freeze_named(FrozenHeapName::user("//builtins:rules.scl"))
            .unwrap()
    })
}

/// Returns a vector such that `v[OutputType as usize]` is the builtin rule for that output type.
pub fn extract_builtin_rules<C: EvalContextAttrExt>(
    module: &FrozenModule,
) -> Vec<OwnedFrozen<ValueTyped<'static, Rule<'static, C>>>> {
    let mut rules = Vec::new();
    for output_type in OutputType::iter() {
        rules.push(
            module
                .get(&output_type.to_string())
                .unwrap()
                .downcast_starlark::<Rule<'static, C>>()
                .unwrap(),
        );
        assert!(rules.len() == output_type as usize);
    }
    // Shift all elements one to the right by inserting a dummy element
    // Output types start at 1, while indexes start at 0
    rules.insert(0, rules[0].clone());
    rules
}

/// Registers the built-in `alias(name, actual, ...)` rule as a global.
pub fn register_alias_global<C: EvalContextAttrExt + crate::CtxMethods>(
    builder: &mut starlark::environment::GlobalsBuilder,
) where
    <C::Session as types::Session>::TargetRef: TargetAttrExt,
{
    let frozen_module = starlark::environment::Module::with_temp_heap(|module| {
        module.frozen_heap(|heap, edge| {
            let mut attrs = starlark::collections::SmallMap::new();
            attrs.insert("actual".to_owned(), attr::AttrSchema::mandatory_label());
            let mut rule = Rule::<C>::new(
                attrs,
                None,
                starlark::values::Value::new_none(),
                Vec::new(),
                Some(true),
                &heap,
                starlark::values::HeapEdge::identity(),
            )
            .unwrap();
            rule.implementation = crate::rule::RuleImplementation::Alias;
            rule.set_name("alias");
            let frozen_value = heap.alloc(rule);
            module.set("alias", edge.rebrand(frozen_value.to_value()));
        });
        module
            .freeze_named(starlark::values::FrozenHeapName::user("//builtins:alias"))
            .unwrap()
    });
    builder.set("alias", frozen_module.get("alias").unwrap());
}

/// Registers standard target rules in the session.
#[macro_export]
macro_rules! register_rule_globals {
    ($builder:expr, $ctx_type:ty) => {
        #[starlark_derive::starlark_module]
        fn register_rule_globals(builder: &mut starlark::environment::GlobalsBuilder) {
            fn rule<'v>(
                #[starlark(require = named)] implementation: starlark::values::Value<'v>,
                #[starlark(require = named)] parent: Option<
                    starlark::values::ValueTyped<'v, $crate::Rule<'v, $ctx_type>>,
                >,
                #[starlark(require = named)] attrs: Option<
                    starlark::collections::SmallMap<&str, &'v attr::AttrSchema<'v>>,
                >,
                #[starlark(require = named)] provides: Option<
                    starlark::values::list::UnpackList<
                        starlark::values::ValueTyped<'v, $crate::providers::ProviderType<'v>>,
                    >,
                >,
                #[starlark(require = named)] callable_from_starlark: Option<bool>,
                eval: &mut starlark::eval::Evaluator<'v, '_, '_>,
            ) -> starlark::Result<starlark::values::Value<'v>> {
                // Rules can only be created while loading scl files, not in macros or rule
                // implementations.
                use types::{EvalContext, EvaluatorContextExt};
                eval.context::<$ctx_type>().require_bzl()?;

                let attrs = attrs.unwrap_or_default();
                let attrs = attrs
                    .into_iter()
                    .map(|(k, v)| (k.to_string(), v.clone()))
                    .collect();
                let provides = provides.map(|p| p.items).unwrap_or_default();
                let rule = eval.frozen_heap(|heap, edge| {
                    <$crate::Rule<'v, $ctx_type>>::new(
                        attrs,
                        parent,
                        implementation,
                        provides,
                        callable_from_starlark,
                        &heap,
                        edge,
                    )
                })?;
                Ok(eval.heap().alloc(rule))
            }
        }
        register_rule_globals($builder);
    };
}

#[cfg(test)]
pub(crate) mod tests {
    use starlark::values::list::UnpackList;

    pub(crate) fn new_assert() -> testutils::Assert {
        testutils::Assert::new_rule_assert()
    }

    #[test]
    fn test_rule_creation() {
        let mut a = new_assert();
        let rule_value = a.pass(
            r#"
my_rule = rule(implementation = None)
my_rule
"#,
        );
        a.modify_globals(move |b| {
            b.set("my_rule", rule_value.clone());
        });

        a.eq(
            r#"
my_rule2 = rule(implementation = None)
[str(my_rule), str(my_rule2), str(rule(implementation = None))]
"#,
            UnpackList {
                items: vec![
                    "<rule: my_rule>".to_owned(),
                    "<rule: my_rule2>".to_owned(),
                    "<anonymous rule>".to_owned(),
                ],
            },
        );

        a.fail(
            r#"
x = [rule(implementation = None)]
"#,
            "Rule must be assigned to a global variable to be used",
        );

        a.fail(
            "rule()",
            "Missing named-only parameter `implementation` for call to `rule`",
        );

        a.fail(
            r#"rule(implementation = lambda ctx: None, attrs = {"name": attr.string()})"#,
            "Attribute 'name' is reserved",
        );
    }

    #[test]
    fn test_reserved_attributes() {
        let mut a = new_assert();

        a.pass(
            r#"
my_rule = rule(
    implementation = lambda ctx: [],
    attrs = {
        "deps": attr.label_list(),
        "sources": attr.label_list(),
    },
)
"#,
        );

        a.fail(
            r#"
load("//builtins:rules.scl", "static_library")
rule(
    implementation = lambda ctx: [],
    parent = static_library,
    attrs = {"deps": attr.label_list()},
)
"#,
            "Attribute 'deps' is reserved",
        );

        a.fail(
            r#"
load("//builtins:rules.scl", "rust_library")
rule(
    implementation = lambda ctx: [],
    parent = rust_library,
    attrs = {"outputs": attr.string_list()},
)
"#,
            "Attribute 'outputs' is reserved",
        );
    }

    #[test]
    fn test_non_parent_builtin_not_exported() {
        let mut a = new_assert();
        a.fail(
            r#"load("//builtins:rules.scl", "pool")"#,
            "Module has no symbol `pool`",
        );
        a.fail(
            r#"load("//builtins:rules.scl", "toolchain")"#,
            "Module has no symbol `toolchain`",
        );
    }

    #[test]
    fn test_inherit_from_action() {
        let mut a = new_assert();
        a.pass(
            r#"
load("//builtins:rules.scl", "action")
my_action = rule(implementation = None, parent = action)
"#,
        );
    }

    #[test]
    fn test_callable_from_starlark() {
        let mut a = new_assert();
        a.fail(
            r#"
load("//builtins:rules.scl", "action")
action(name = "foo")
"#,
            "Rule 'action' cannot be called from Starlark: Use a custom starlark rule with \
             ctx.actions.run instead",
        );
        a.module(
            "rules.scl",
            r#"
load("//builtins:rules.scl", "executable")
inherited_false = rule(implementation = None, parent = executable)
opted_in = rule(implementation = None, parent = executable, callable_from_starlark = True)
inherited_true = rule(implementation = None, parent = opted_in)
opted_out = rule(implementation = None, callable_from_starlark = False)
pure_default = rule(implementation = None)
"#,
        );
        a.fail(
            r#"
load("rules.scl", "inherited_false")
inherited_false(name = "a")
"#,
            "Rule 'inherited_false' cannot be called from Starlark",
        );
        a.fail(
            r#"
load("rules.scl", "opted_out")
opted_out(name = "b")
"#,
            "Rule 'opted_out' cannot be called from Starlark",
        );
        a.pass(
            r#"
load("rules.scl", "inherited_true", "opted_in", "pure_default")
opted_in(name = "c")
inherited_true(name = "d")
pure_default(name = "e")
"#,
        );
    }

    #[test]
    fn test_override_builtin() {
        let mut a = new_assert();
        a.fail(
            r#"
load("//builtins:rules.scl", "source_set")
rule(
    implementation = None,
    parent = source_set,
    attrs = {"defines": attr.string_list()},
)
"#,
            "Attribute 'defines' is reserved",
        );
        a.fail(
            r#"
load("//builtins:rules.scl", "source_set")
rule(
    implementation = None,
    parent = source_set,
    attrs = {"custom": attr.string(override_builtin = True)},
)
"#,
            "Attribute 'custom' sets override_builtin = True, which is only valid for built-in GN attributes",
        );
        a.fail(
            r#"
rule(
    implementation = None,
    attrs = {"defines": attr.string_list(override_builtin = True)},
)
"#,
            "Attribute 'defines' sets override_builtin = True, but this rule does not inherit from a built-in GN rule",
        );
        a.pass(
            r#"
load("//builtins:rules.scl", "source_set")
r = rule(
    implementation = None,
    parent = source_set,
    attrs = {"defines": attr.string_list(override_builtin = True)},
)
"#,
        );
    }

    #[test]
    fn test_alias_cannot_be_parent() {
        let mut a = new_assert();
        a.fail(
            r#"
rule(implementation = None, parent = alias)
"#,
            "Cannot inherit from alias()",
        );
    }
}

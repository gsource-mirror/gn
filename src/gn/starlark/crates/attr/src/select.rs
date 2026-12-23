// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::fmt::{self, Display, Formatter, Write as _};

use allocative::Allocative;
use starlark::{
    collections::SmallMap,
    values::{ProvidesStaticType, StarlarkValue, Value, dict::DictRef},
};
use starlark_derive::{Freeze, NoSerialize, Trace, starlark_value};
use types::{EvaluatorContextExt as _, Label};

/// A Starlark `select(...)` expression mapping condition labels (and an optional
/// `//conditions:default` fallback) to branch values.
#[derive(Allocative, Clone, Debug, Freeze, NoSerialize, ProvidesStaticType, Trace)]
#[repr(C)]
pub struct Selector<'v> {
    /// Condition target labels mapped to their corresponding branch values.
    pub conditions: SmallMap<Label, Value<'v>>,
    /// Fallback value for `"//conditions:default"`, if provided.
    pub default: Option<Value<'v>>,
    /// Custom error message when no condition matches and no default is set.
    pub no_match_error: Option<String>,
}

impl<'v> Display for Selector<'v> {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        write!(f, "select({:?})", self.conditions)
    }
}

starlark::starlark_complex_value!(pub Selector);

#[starlark_value(type = "select")]
impl<'v> StarlarkValue<'v> for Selector<'v> {
    type Canonical = Self;

    fn collect_repr(&self, collector: &mut String) {
        write!(collector, "{self:?}").unwrap();
    }

    fn collect_str(&self, collector: &mut String) {
        write!(collector, "{self}").unwrap();
    }
}

/// Parses a `select(x, no_match_error = "")` call into a [`Selector`].
pub fn select_constructor<'v, C: types::EvalContext>(
    x: DictRef<'v>,
    no_match_error: Option<String>,
    eval: &mut starlark::eval::Evaluator<'v, '_, '_>,
) -> starlark::Result<Selector<'v>> {
    if x.is_empty() {
        return Err(crate::Error::EmptySelect.into());
    }

    let package = eval.context::<C>().current_package();
    let mut conditions = SmallMap::new();
    let mut default = None;

    for (k, v) in x.iter() {
        let Some(key) = k.unpack_str() else {
            return Err(crate::Error::SelectKeyMustBeString(k.to_repr()).into());
        };
        if Selector::from_value(v).is_some() {
            return Err(crate::Error::NestedSelect.into());
        }
        if key == "//conditions:default" {
            default = Some(v);
        } else {
            let label = Label::parse_maybe_label(key, package, true)?
                .ok_or_else(|| crate::Error::NotALabel(key.to_owned()))?;
            if conditions.insert(label.clone(), v).is_some() {
                return Err(crate::Error::DuplicateSelectCondition(label).into());
            }
        }
    }
    if conditions.is_empty() {
        return Err(crate::Error::DefaultOnlySelect.into());
    }

    Ok(Selector {
        conditions,
        default,
        no_match_error: no_match_error.filter(|s| !s.is_empty()),
    })
}

/// Registers the Starlark `select(...)` global for the given `EvalContext` type.
#[macro_export]
macro_rules! select_globals {
    ($builder:expr, $ctx:ty) => {{
        #[starlark_derive::starlark_module]
        fn register_select(builder: &mut starlark::environment::GlobalsBuilder) {
            fn select<'v>(
                #[starlark(require = pos)] x: starlark::values::dict::DictRef<'v>,
                #[starlark(require = named, default = "")] no_match_error: &str,
                eval: &mut starlark::eval::Evaluator<'v, '_, '_>,
            ) -> starlark::Result<$crate::select::Selector<'v>> {
                $crate::select::select_constructor::<$ctx>(
                    x,
                    (!no_match_error.is_empty()).then(|| no_match_error.to_owned()),
                    eval,
                )
            }
        }
        register_select($builder);
    }};
}

#[cfg(test)]
mod tests {
    use starlark::values::UnpackValue as _;

    use super::*;

    fn new_assert() -> testutils::Assert {
        let mut a = testutils::Assert::default();
        a.modify_globals(|builder| {
            select_globals!(builder, testutils::FakeEvalContext);
        });
        a
    }

    #[test]
    fn test_select_parses_labels_and_default() {
        let mut a = new_assert();

        a.pass(
            r#"select({
    ":local": ["a"],
    "//pkg:explicit": ["b"],
    "//pkg/shorthand": ["c"],
    "//conditions:default": ["d"],
}, no_match_error = "custom error")"#,
        )
        .by_ref(|val| {
            let selector = <&Selector>::unpack_value_err(*val).unwrap();
            assert_eq!(selector.conditions.len(), 3);
            assert!(
                selector
                    .conditions
                    .contains_key(&Label::parse("//:local", types::PackageRef::root()).unwrap())
            );
            assert!(
                selector.conditions.contains_key(
                    &Label::parse("//pkg:explicit", types::PackageRef::root()).unwrap()
                )
            );
            assert!(selector.conditions.contains_key(
                &Label::parse("//pkg/shorthand:shorthand", types::PackageRef::root()).unwrap()
            ));
            assert!(selector.default.is_some());
            assert_eq!(selector.no_match_error.as_deref(), Some("custom error"));
        });
    }

    #[test]
    fn test_select_errors() {
        let mut a = new_assert();

        a.fail("select({})", "select() cannot be called with an empty dict");
        a.fail("select({1: ['a']})", "select() dict keys must be strings");
        a.fail(
            r#"select({":a": select({":b": ["x"]})})"#,
            "select() cannot be nested",
        );
        a.fail(
            r#"select({":a": ["x"], "//:a": ["y"]})"#,
            "Duplicate select() condition",
        );
        a.fail(
            r#"select({"not_a_label": ["x"]})"#,
            "value `not_a_label` is not a label",
        );
    }
}

// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::{cell::OnceCell, fmt, marker::PhantomData, str::FromStr as _};

use allocative::Allocative;
use attr::{Attr, AttrSchema, CtxAttrSchema, traits::EvalContextAttrExt};
use providers::ProviderType;
use starlark::{
    any::ProvidesStaticType,
    collections::SmallMap,
    eval::{Arguments, Evaluator, ParametersSpec, ParametersSpecParam},
    values::{
        AllocFrozenValue, AllocValue, Freeze, FreezeResult, Freezer, FrozenHeap, Heap, HeapEdge,
        StarlarkValue, Trace, Value, ValueTyped,
        list::{AllocList, UnpackList},
    },
};
use starlark_derive::{NoSerialize, starlark_value};
pub use types::OutputType;
use types::{BuiltinAttr, EvaluatorContextExt as _, Scope as _, util::uniquify_small_vec};

/// How a rule's implementation is executed.
#[derive(Allocative, Debug, Freeze, NoSerialize, Trace)]
pub(crate) enum RuleImplementation<'v> {
    Builtin,
    Starlark(Value<'v>),
    Alias,
}

/// Representation of a Starlark rule object.
///
/// Rules represent target definitions in GN (e.g., `executable`, `source_set`,
/// or custom rules declared via `rule()`).
///
/// The generic parameter `C` represents the execution context. This is required
/// because although we don't store it in the rule object itself, `invoke`
/// requires a concrete execution context.
#[derive(Allocative, NoSerialize, ProvidesStaticType, Trace)]
#[trace(bound = "C: EvalContextAttrExt")]
pub struct Rule<'v, C: EvalContextAttrExt + 'static> {
    pub(crate) schema: CtxAttrSchema<'v>,
    // Filled after `export_as` is called (or at creation for builtins).
    // Contains the name of the rule, and the signature required to call it.
    #[trace(static)]
    pub(crate) once_named: OnceCell<(String, ParametersSpec<Value<'static>>)>,
    // output_type is set to the output type of the transitive parent.
    // Eg. if a rule's chain of parents eventually resolves to static_library, then this will be
    // static_library.
    pub(crate) output_type: Option<OutputType>,
    pub(crate) implementation: RuleImplementation<'v>,
    pub(crate) parent: Option<ValueTyped<'v, Self>>,
    pub(crate) provides: Vec<ValueTyped<'v, ProviderType<'v>>>,
    callable_from_starlark: bool,
    pub(crate) _phantom: PhantomData<C>,
}

// Safety: Rule does not automatically derive Send because of C, but C is only in PhantomData.
unsafe impl<'v, C: EvalContextAttrExt> Send for Rule<'v, C> {}
// Safety: Rule does not automatically derive Sync because of C, but C is only in PhantomData.
unsafe impl<'v, C: EvalContextAttrExt> Sync for Rule<'v, C> {}

impl<'v, C: EvalContextAttrExt> fmt::Debug for Rule<'v, C> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Display::fmt(self, f)
    }
}

/// Some reserved attributes are currently in use (eg. name).
/// Others are reserved for future use, so we disallow them in case we want to
/// support them in the future.
const RESERVED_ATTRS: &[&str] = &["name", "testonly", "visibility"];

fn merge_attrs<'v>(
    parent_attrs: &SmallMap<String, AttrSchema<'v>>,
    mut child_attrs: SmallMap<String, AttrSchema<'v>>,
) -> Result<SmallMap<String, AttrSchema<'v>>, starlark::Error> {
    let mut merged = SmallMap::with_capacity(parent_attrs.len() + child_attrs.len());

    // Order matters. Parent attributes need to be added first. This allows the
    // static_library builtin, for example, to declare attrs = `{"public": ...,
    // "sources": ...}`, then it can simply set `values = [target.public(),
    // target.sources(), starlark parameters]`
    for (name, parent_schema) in parent_attrs {
        if let Some(child_schema) = child_attrs.shift_remove(name) {
            parent_schema.check_override(name, &child_schema)?;
            merged.insert(name.clone(), child_schema);
        } else {
            merged.insert(name.clone(), parent_schema.clone());
        }
    }

    for (name, child_schema) in child_attrs {
        merged.insert(name, child_schema);
    }

    Ok(merged)
}

fn check_callable_from_starlark(
    name: Option<&str>,
    output_type: Option<OutputType>,
) -> Result<(), crate::Error> {
    let Some(output_type) = output_type else {
        return Ok(());
    };
    let disallow = |reason| {
        Err(crate::Error::RuleCannotBeCalledFromStarlarkWithReason(
            name.unwrap_or_else(|| output_type.into()).to_owned(),
            reason,
        ))
    };
    match output_type {
        // We technically *can* call many more rules from starlark.
        // But whether it's a good idea is another question, and adding to an
        // allowlist is much easier than removing what was previously allowed.
        OutputType::Group
        | OutputType::Executable
        | OutputType::SharedLibrary
        | OutputType::StaticLibrary
        | OutputType::SourceSet
        | OutputType::RustLibrary
        | OutputType::RustProcMacro
        | OutputType::Config => Ok(()),
        OutputType::Copy => disallow(
            "Use a custom starlark rule, but also consider whether you really need this. \
             Providers mostly make this redundant",
        ),
        OutputType::Action => disallow("Use a custom starlark rule with ctx.actions.run instead"),
        OutputType::ActionForeach => {
            disallow("Use a custom starlark rule calling ctx.actions.run per input instead")
        },
        OutputType::GeneratedFile => {
            disallow("Prefer creating a custom starlark rule that calls ctx.actions.write")
        },
        OutputType::CreateBundle | OutputType::BundleData => {
            disallow("Bundles are redundant in starlark. Use providers instead")
        },
        OutputType::LoadableModule | OutputType::Pool | OutputType::Toolchain => disallow(
            "Unclear what the use case is for calling this from starlark; if you want it, file a \
             bug and describe your use case",
        ),
    }
}

impl<'v, C: EvalContextAttrExt> Rule<'v, C> {
    /// Creates a new `Rule` with the given attributes, implementation, and
    /// parent.
    pub fn new<'fh>(
        attrs: SmallMap<String, AttrSchema<'v>>,
        parent: Option<ValueTyped<'v, Self>>,
        implementation: Value<'v>,
        mut provides: Vec<ValueTyped<'v, ProviderType<'v>>>,
        callable_from_starlark: Option<bool>,
        frozen_heap: &FrozenHeap<'fh>,
        edge: HeapEdge<'v, 'fh>,
    ) -> Result<Self, starlark::Error> {
        for name in attrs.keys() {
            if RESERVED_ATTRS.contains(&name.as_str()) {
                return Err(crate::Error::ReservedAttribute(name.clone()).into());
            }
        }

        let (output_type, attrs) = match parent {
            Some(p) => {
                if matches!(p.as_ref().implementation, RuleImplementation::Alias) {
                    return Err(crate::Error::CannotInheritFromAlias.into());
                }
                let output_type = p.as_ref().output_type;
                if let Some(output_type) = output_type {
                    debug_assert!(output_type.is_creatable());
                    for (name, schema) in &attrs {
                        let is_builtin = BuiltinAttr::from_str(name).is_ok();
                        if is_builtin && !schema.override_builtin() {
                            return Err(crate::Error::ReservedAttribute(name.clone()).into());
                        }
                        if !is_builtin && schema.override_builtin() {
                            return Err(
                                crate::Error::OverrideBuiltinNotBuiltin(name.clone()).into()
                            );
                        }
                    }
                } else if let Some((name, _)) = attrs.iter().find(|(_, s)| s.override_builtin()) {
                    return Err(
                        crate::Error::OverrideBuiltinWithoutBuiltinParent(name.clone()).into(),
                    );
                }
                provides.extend_from_slice(&p.as_ref().provides);
                (output_type, merge_attrs(p.as_ref().schema.attrs(), attrs)?)
            },
            None => {
                if let Some((name, _)) = attrs.iter().find(|(_, s)| s.override_builtin()) {
                    return Err(
                        crate::Error::OverrideBuiltinWithoutBuiltinParent(name.clone()).into(),
                    );
                }
                (None, attrs)
            },
        };
        uniquify_small_vec(&mut provides);

        let callable_from_starlark = callable_from_starlark
            .unwrap_or_else(|| parent.is_none_or(|p| p.as_ref().callable_from_starlark));
        if callable_from_starlark {
            check_callable_from_starlark(None, output_type)?;
        }

        let schema = CtxAttrSchema::new(attrs, output_type, frozen_heap, edge);
        Ok(Self {
            schema,
            once_named: Default::default(),
            output_type,
            implementation: RuleImplementation::Starlark(implementation),
            parent,
            provides,
            callable_from_starlark,
            _phantom: PhantomData,
        })
    }

    /// Creates a new `Rule` for a built-in rule.
    pub fn new_builtin(builtin: OutputType, frozen_heap: &FrozenHeap<'v>) -> Self {
        let schema = CtxAttrSchema::new(
            SmallMap::new(),
            Some(builtin),
            frozen_heap,
            HeapEdge::identity(),
        );
        let name: &str = builtin.into();
        let signature = build_signature(name, &schema, true);
        let once_named = OnceCell::new();
        drop(once_named.set((name.to_owned(), signature)));
        Self {
            schema,
            once_named,
            output_type: Some(builtin),
            implementation: RuleImplementation::Builtin,
            parent: None,
            provides: Vec::new(),
            callable_from_starlark: false,
            _phantom: PhantomData,
        }
    }

    /// Returns `true` if this rule is a built-in GN rule (e.g. `executable`, `source_set`).
    pub fn is_builtin(&self) -> bool {
        self.output_type.is_some() && self.parent.is_none()
    }

    /// If this rule is not a pure starlark rule, returns the underlying GN target type.
    pub fn output_type(&self) -> Option<OutputType> {
        self.output_type
    }

    /// Sets the rule's name and builds its call signature (used for built-in
    /// rules not exported via Starlark global assignment).
    pub(crate) fn set_name(&self, name: &str) {
        let signature = build_signature(name, &self.schema, self.output_type.is_some());
        drop(self.once_named.set((name.to_owned(), signature)));
    }

    /// Returns the name of the rule. Can only be called if it has been named already
    pub fn name(&self) -> &str {
        &self
            .once_named
            .get()
            .expect("calling rule.name() on an unnamed rule")
            .0
    }

    fn create_attr(
        &self,
        name: &str,
        schema: &attr::AttrSchema<'_>,
        value_opt: Option<Value<'_>>,
        package: &types::PackageRef,
        path_resolver: &types::PathResolver,
        macro_origin: types::MacroOrigin,
    ) -> starlark::Result<Attr> {
        let (rule_name, _) = self.once_named.get().ok_or(crate::Error::RuleMustBeNamed)?;
        Attr::create(schema, value_opt, package, path_resolver, macro_origin).map_err(|err| {
            if let starlark::ErrorKind::Other(anyhow_err) = err.kind()
                && anyhow_err
                    .downcast_ref::<attr::Error>()
                    .is_some_and(|e| matches!(e, attr::Error::MandatoryAttribute))
            {
                crate::Error::MissingParameter {
                    param: name.to_owned(),
                    rule: rule_name.to_owned(),
                }
                .into()
            } else {
                crate::Error::InvalidAttribute {
                    name: name.to_owned(),
                    rule: rule_name.to_owned(),
                    error: err.without_diagnostic().to_string(),
                }
                .into()
            }
        })
    }

    fn immortalize_me(me: Value<'v>) -> Value<'static> {
        // Safety: Because rules cannot be created and invoked in the same module (creation requires
        // a .bzl module and invocation requires a macro module), they must be frozen.
        debug_assert!(me.is_frozen(), "Rule must be frozen before invocation");
        // Safety: `me` is receiver of type `Rule`, stored in a frozen heap.
        // Because:
        // * The rule must be frozen in a .bzl module.
        // * .bzl modules are stored in the loader.
        // * The loader doesn't allow overwriting modules
        // * BuildSettings stores Session, which stores Loader, so the loader lives forever.
        // The module containing the rule must thus live forever.
        unsafe { std::mem::transmute(me) }
    }

    fn finish_invoke(
        &self,
        me: Value<'static>,
        target_name: &str,
        attrs: Vec<Attr>,
        scope: std::pin::Pin<&mut C::Scope>,
        context: &C,
    ) -> starlark::Result<()> {
        context.create_target(self.output_type, target_name, scope, me, attrs)
    }

    /// Invokes this rule directly from GN using an existing GN `Scope`.
    pub fn invoke_from_gn(
        &self,
        me: Value<'v>,
        target_name: &str,
        mut scope: std::pin::Pin<&mut C::Scope>,
        context: &C,
        heap: &Heap<'_>,
    ) -> starlark::Result<()> {
        let (_, macro_origin) = context.require_macro()?;
        let _ = self.once_named.get().ok_or(crate::Error::RuleMustBeNamed)?;
        let me = Self::immortalize_me(me);
        let package = context.current_package();
        let path_resolver = context.path_resolver();

        let attrs = self
            .schema
            .attrs()
            .iter()
            .map(|(name, schema)| {
                let value_opt = scope.as_mut().get(name, heap);
                self.create_attr(
                    name,
                    schema,
                    value_opt,
                    package,
                    path_resolver,
                    macro_origin,
                )
            })
            .collect::<Result<Vec<_>, _>>()?;

        self.finish_invoke(me, target_name, attrs, scope, context)
    }
}

pub(crate) fn build_signature(
    name: &str,
    schema: &CtxAttrSchema<'_>,
    is_builtin: bool,
) -> ParametersSpec<Value<'static>> {
    let named_only: Vec<_> = std::iter::once(("name", ParametersSpecParam::Required))
        .chain(std::iter::once((
            "visibility",
            ParametersSpecParam::Optional,
        )))
        .chain(std::iter::once(("testonly", ParametersSpecParam::Optional)))
        .chain(
            schema
                .attrs()
                .iter()
                .map(|(k, attr)| (k.as_str(), attr.as_param_spec())),
        )
        .collect();

    ParametersSpec::new_parts(name, vec![], vec![], false, named_only, is_builtin)
}

/// Converts Starlark visibility patterns to GN visibility patterns.
pub fn convert_visibility(
    vis: Vec<&str>,
    macro_origin: types::MacroOrigin,
) -> starlark::Result<Vec<String>> {
    vis.into_iter()
        .map(|s| {
            if s.contains('*') {
                return match macro_origin {
                    types::MacroOrigin::Gn => Ok(s.to_owned()),
                    types::MacroOrigin::Starlark => {
                        Err(crate::Error::InvalidVisibilityWildcard(s.to_owned()).into())
                    },
                };
            }
            if s == "//visibility:public" {
                return Ok("*".to_owned());
            }
            if s == "//visibility:private" {
                return Ok(":*".to_owned());
            }
            if let Some(pkg) = s.strip_suffix(":__pkg__") {
                return match pkg {
                    "" => Ok(":*".to_owned()),
                    _ => {
                        types::PackageRef::new(pkg)?;
                        Ok(format!("{pkg}:*"))
                    },
                };
            }
            if let Some(pkg) = s.strip_suffix(":__subpackages__") {
                return match pkg {
                    "" => Ok("./*".to_owned()),
                    "//" => Ok("//*".to_owned()),
                    _ => {
                        types::PackageRef::new(pkg)?;
                        Ok(format!("{pkg}/*"))
                    },
                };
            }
            Ok(s.to_owned())
        })
        .collect()
}

#[starlark_value(type = "rule")]
impl<'v, C: EvalContextAttrExt> StarlarkValue<'v> for Rule<'v, C>
where
    Self: ProvidesStaticType<'v>,
{
    type Canonical = Self;

    fn export_as(
        &self,
        variable_name: &str,
        _eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<()> {
        let signature = build_signature(variable_name, &self.schema, self.output_type.is_some());
        drop(self.once_named.set((variable_name.to_owned(), signature)));
        Ok(())
    }

    /// Invoking a rule generates a target.
    /// Note: This is only used when calling my_rule(...) from *starlark*.
    /// When calling from GN directly, we use `invoke_from_gn` to handle
    /// scoping correctly.
    fn invoke(
        &self,
        me: Value<'v>,
        args: &Arguments<'v, '_>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let (name, signature) = self.once_named.get().ok_or(crate::Error::RuleMustBeNamed)?;

        // Rules can only be invoked in macro contexts.
        eval.context::<C>().require_macro()?;
        if !self.callable_from_starlark {
            check_callable_from_starlark(Some(name), self.output_type)?;
            return Err(crate::Error::RuleCannotBeCalledFromStarlark(name.to_owned()).into());
        }

        let me = Self::immortalize_me(me);
        let signature = HeapEdge::immortal().rebrand_ref(signature);

        signature.parser(args, eval, |param_parser, eval| {
            let target_name: &str = param_parser.next()?;

            let context = eval.context::<C>();
            let (mut scope, macro_origin) = context.require_macro()?;
            let package = context.current_package();
            let path_resolver = context.path_resolver();

            let visibility = param_parser
                .next_opt::<UnpackList<&str>>()?
                .map(|l| convert_visibility(l.items, macro_origin))
                .transpose()?
                .map(|v| eval.heap().alloc(AllocList(v)))
                .or_else(|| match macro_origin {
                    types::MacroOrigin::Starlark => {
                        Some(match &context.package_config().default_visibility {
                            Some(v) => eval.heap().alloc(AllocList(v.iter().map(String::as_str))),
                            None => eval.heap().alloc(AllocList([":*"])),
                        })
                    },
                    types::MacroOrigin::Gn => None,
                })
                .map(|v| ("visibility", v));

            // Don't bother creating testonly = false in Starlark, only bother when it's true.
            let testonly = param_parser
                .next_opt::<bool>()?
                .unwrap_or_else(|| match macro_origin {
                    types::MacroOrigin::Starlark => context.package_config().default_testonly,
                    types::MacroOrigin::Gn => false,
                })
                .then_some(("testonly", Value::new_bool(true)));

            let attrs = self
                .schema
                .attrs()
                .iter()
                .map(|(name, schema)| {
                    let value_opt: Option<Value<'v>> = param_parser.next_opt()?;
                    self.create_attr(
                        name,
                        schema,
                        value_opt,
                        package,
                        path_resolver,
                        macro_origin,
                    )
                })
                .collect::<Result<Vec<_>, _>>()?;

            let mut child_scope = if self.output_type.is_some() {
                // Collect all the arguments we don't recognise and pass them to the native
                // implementation.
                let kwargs: SmallMap<String, Value<'v>> = param_parser.next()?;
                scope.as_mut().copy_with(
                    kwargs
                        .iter()
                        .map(|(k, v)| (k.as_str(), *v))
                        .chain(visibility)
                        .chain(testonly),
                )?
            } else {
                scope
                    .as_mut()
                    .copy_with(visibility.into_iter().chain(testonly))?
            };
            self.finish_invoke(
                me,
                target_name,
                attrs,
                C::Scope::as_pin_mut(&mut child_scope),
                context,
            )?;
            if self.output_type.is_some() {
                let mut params = child_scope.unused_vars();
                if !params.is_empty() {
                    // For determinism.
                    params.sort();
                    return Err(crate::Error::ExtraParameters {
                        params,
                        rule: name.to_owned(),
                    }
                    .into());
                }
            }

            Ok(Value::new_none())
        })
    }
}

impl<'v, C: EvalContextAttrExt> Freeze<'v> for Rule<'v, C> {
    type Frozen<'fv> = Rule<'fv, C>;

    fn freeze<'fv>(self, freezer: &Freezer<'v, 'fv>) -> FreezeResult<Self::Frozen<'fv>> {
        if self.once_named.get().is_none() {
            return Err(crate::Error::RuleMustBeNamed.into());
        }
        Ok(Rule {
            schema: self.schema.freeze(freezer)?,
            once_named: self.once_named,
            output_type: self.output_type,
            implementation: self.implementation.freeze(freezer)?,
            parent: self.parent.freeze(freezer)?,
            provides: self.provides.freeze(freezer)?,
            callable_from_starlark: self.callable_from_starlark,
            _phantom: PhantomData,
        })
    }
}

impl<'v, C: EvalContextAttrExt> AllocValue<'v> for Rule<'v, C> {
    #[inline]
    fn alloc_value(self, heap: Heap<'v>) -> Value<'v> {
        heap.alloc_complex(self)
    }
}

impl<'fv, C: EvalContextAttrExt> AllocFrozenValue<'fv> for Rule<'fv, C> {
    #[inline]
    fn alloc_frozen_value(self, heap: FrozenHeap<'fv>) -> Value<'fv> {
        heap.alloc_simple_typed(self).to_value()
    }
}

impl<'v, C: EvalContextAttrExt> fmt::Display for Rule<'v, C> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if let Some((name, _)) = self.once_named.get() {
            write!(f, "<rule: {name}>")
        } else {
            write!(f, "<anonymous rule>")
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_convert_visibility() {
        assert_eq!(
            convert_visibility(
                vec![
                    "//visibility:public",
                    "//visibility:private",
                    ":__pkg__",
                    "//:__pkg__",
                    "//foo/bar:__pkg__",
                    ":__subpackages__",
                    "//:__subpackages__",
                    "//foo/bar:__subpackages__",
                    "//foo/bar:baz",
                    ":baz",
                ],
                types::MacroOrigin::Starlark,
            )
            .unwrap(),
            vec![
                "*",
                ":*",
                ":*",
                "//:*",
                "//foo/bar:*",
                "./*",
                "//*",
                "//foo/bar/*",
                "//foo/bar:baz",
                ":baz",
            ]
        );

        for invalid in ["*", ":*", "//foo:*", "//foo/*", "./*", "foo:__pkg__"] {
            assert!(
                convert_visibility(vec![invalid], types::MacroOrigin::Starlark).is_err(),
                "expected invalid visibility: {invalid}"
            );
        }

        // From GN, wildcards are allowed alongside Starlark visibility patterns.
        assert_eq!(
            convert_visibility(
                vec!["*", "//foo:*", "//bar:__pkg__"],
                types::MacroOrigin::Gn,
            )
            .unwrap(),
            vec!["*", "//foo:*", "//bar:*"]
        );
    }
}

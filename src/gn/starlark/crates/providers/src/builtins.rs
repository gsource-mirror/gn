// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use starlark::{
    environment::{FrozenModule, Globals, GlobalsBuilder, Module},
    eval::{
        Evaluator,
        ParametersSpecParam::{Defaulted, Required},
    },
    syntax::{AstModule, Dialect},
    values::{FrozenHeapName, Heap, OwnedFrozen, ProvidesStaticType, Value, ValueTyped},
};

use crate::{ProviderId, ProviderInstance, ProviderType};

// Stable IDs for built-in providers.
pub(crate) const DEFAULT_INFO_ID: ProviderId = ProviderId::builtin(1);
pub(crate) const INPUTS_INFO_ID: ProviderId = ProviderId::builtin(2);
pub(crate) const SUBSTITUTIONS_INFO_ID: ProviderId = ProviderId::builtin(3);

/// Holds the global built-in provider types and default instances created at
/// initialization time.
///
/// Builtin providers are no different to any other providers, except that
/// rather than just being metadata passed between targets, GN does something
/// special with them.
/// * DefaultInfo(files=depset(...)) (https://bazel.build/rules/lib/providers/DefaultInfo)
///   * The "outputs" of a rule. Building the alias for the target builds all files in DefaultInfo.
///   * Unlike all other providers, available globally without calling `load`
/// * GnInputsInfo(files={"*.o": depset(...)})
///   * When the target is a mixed C++/starlark target, this adds the specified inputs as implicit
///     inputs to ninja actions C++ generates for this target matching the given path suffix.
/// * GnSubstitutionsInfo:
///
///   ```rust
///   GnSubstitutionsInfo(substitutions=struct(
///      foo = [ctx.actions.args().add("--foo", ctx.file.foo)]
///   ))
///   ```
///   * Adds "starlark_foo = --foo path/to/foo" to the ninja file
///   * Adding command = "... {{starlark:foo}}" to your GN tool will allow us to use this in GN.
pub struct BuiltinProviders(OwnedFrozen<BuiltinProvidersInternal<'static>>);

#[derive(ProvidesStaticType)]
struct BuiltinProvidersInternal<'v> {
    /// Default instance of `DefaultInfo`.
    default_defaultinfo: Value<'v>,
    default_info: ValueTyped<'v, ProviderType>,
    cc_info: ValueTyped<'v, ProviderType>,
    compilation_context: ValueTyped<'v, ProviderType>,
    config_info: ValueTyped<'v, ProviderType>,
}

impl BuiltinProviders {
    /// Creates a new `BuiltinProviders` from the session globals and the
    /// preloaded `//builtins:cc.scl` module.
    pub fn new(globals: &Globals, cc_module: &FrozenModule) -> Self {
        Self(OwnedFrozen::build(
            FrozenHeapName::user("//builtins:default_defaultinfo"),
            |heap| {
                let load_provider = |val: starlark::values::OwnedFrozenRef<'_, Value<'static>>| {
                    ValueTyped::new(val.add_to_frozen_heap(heap)).unwrap()
                };
                let default_info = load_provider(globals.get_ref("DefaultInfo").unwrap());

                let default_defaultinfo = heap.alloc(ProviderInstance {
                    provider_type: default_info,
                    values: Box::new([
                        Some(heap.alloc(depset::Depset::default())),
                        Some(Value::new_none()),
                    ]),
                });

                let load_cc_provider = |name| load_provider(cc_module.get(name).unwrap().as_ref());

                BuiltinProvidersInternal {
                    default_defaultinfo,
                    default_info,
                    cc_info: load_cc_provider("CcInfo"),
                    compilation_context: load_cc_provider("CompilationContext"),
                    config_info: load_cc_provider("ConfigInfo"),
                }
            },
        ))
    }

    /// Returns the default `DefaultInfo` instance.
    pub fn default_defaultinfo<'v>(&self, heap: &Heap<'v>) -> Value<'v> {
        self.0.by_ref_with_reconstructor(|inner, reconstructor| {
            reconstructor.edge(*heap).rebrand(inner.default_defaultinfo)
        })
    }

    fn alloc_builtin<'v>(
        &self,
        heap: &Heap<'v>,
        provider_type: impl for<'a, 'fv> FnOnce(
            &'a BuiltinProvidersInternal<'fv>,
        ) -> ValueTyped<'fv, ProviderType>,
        fields: &[Value<'v>],
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        let ty = self.0.by_ref_with_reconstructor(|inner, reconstructor| {
            reconstructor.edge(*heap).rebrand(provider_type(inner))
        });
        ProviderInstance::alloc(*heap, ty, fields)
    }

    /// Creates a new `DefaultInfo` instance.
    pub fn new_default_info<'v>(
        &self,
        files: Value<'v>,
        executable: Value<'v>,
        heap: &Heap<'v>,
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        self.alloc_builtin(heap, |inner| inner.default_info, &[files, executable])
    }

    /// Creates a new `CompilationContext` instance.
    pub fn new_compilation_context<'v>(
        &self,
        heap: &Heap<'v>,
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        self.alloc_builtin(heap, |inner| inner.compilation_context, &[])
    }

    /// Creates a new `CcInfo` instance.
    pub fn new_cc_info<'v>(
        &self,
        compilation_context: ValueTyped<'v, ProviderInstance<'v>>,
        heap: &Heap<'v>,
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        self.alloc_builtin(
            heap,
            |inner| inner.cc_info,
            &[compilation_context.to_value()],
        )
    }

    /// Creates a new `ConfigInfo` instance.
    pub fn new_config_info<'v>(
        &self,
        cc_info: ValueTyped<'v, ProviderInstance<'v>>,
        heap: &Heap<'v>,
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        self.alloc_builtin(heap, |inner| inner.config_info, &[cc_info.to_value()])
    }
}

pub(crate) fn register_builtin_providers_globals(builder: &mut GlobalsBuilder) {
    builder.set(
        "DefaultInfo",
        ProviderType::new_builtin(
            DEFAULT_INFO_ID,
            "DefaultInfo",
            &[
                (
                    "files",
                    Defaulted(Some(OwnedFrozen::build(
                        FrozenHeapName::user("//builtins:empty_depset"),
                        |heap| heap.alloc(depset::Depset::default()),
                    ))),
                ),
                ("executable", Defaulted(None)),
            ],
        ),
    );
}

/// Registers and returns the built-in provider types as a frozen module.
/// Preloaded as `//builtins:providers.scl`.
pub fn builtin_providers_module() -> FrozenModule {
    Module::with_temp_heap(|module: Module| {
        module.frozen_heap(|heap, edge| {
            let inputs =
                ProviderType::new_builtin(INPUTS_INFO_ID, "GnInputsInfo", &[("files", Required)]);

            let substitutions = ProviderType::new_builtin(
                SUBSTITUTIONS_INFO_ID,
                "GnSubstitutionsInfo",
                &[("substitutions", Required)],
            );

            let inputs_value = heap.alloc(inputs);
            let substitutions_value = heap.alloc(substitutions);

            module.set("GnInputsInfo", edge.rebrand(inputs_value.to_value()));
            module.set(
                "GnSubstitutionsInfo",
                edge.rebrand(substitutions_value.to_value()),
            );
        });

        module
            .freeze_named(FrozenHeapName::user("//builtins:providers.scl"))
            .unwrap()
    })
}

/// Evaluates and returns the built-in C++ provider types as a frozen module.
/// Preloaded as `//builtins:cc.scl`.
pub fn builtin_cc_module() -> FrozenModule {
    let globals = GlobalsBuilder::new()
        .with(crate::register_providers)
        .build();
    let ast = AstModule::parse(
        "//builtins:cc.scl",
        include_str!("cc.scl").to_owned(),
        &Dialect {
            enable_lambda: false,
            ..Dialect::Standard
        },
    )
    .expect("built-in //builtins:cc.scl must parse");
    Module::with_temp_heap(|module| {
        {
            let mut eval = Evaluator::new(&module);
            eval.eval_module(ast, &globals)
                .expect("built-in //builtins:cc.scl evaluation failed");
        }
        module
            .freeze_named(FrozenHeapName::user("//builtins:cc.scl"))
            .unwrap()
    })
}

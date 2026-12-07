// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use starlark::{
    environment::{FrozenModule, Globals, GlobalsBuilder, Module},
    eval::ParametersSpecParam::{Defaulted, Required},
    values::{FrozenHeapName, Heap, OwnedFrozen, ProvidesStaticType, Value, ValueTyped},
};

use crate::{ProviderId, ProviderInstance, ProviderType};

// Stable IDs for built-in providers.
pub(crate) const DEFAULT_INFO_ID: ProviderId = ProviderId::builtin(1);
pub(crate) const INPUTS_INFO_ID: ProviderId = ProviderId::builtin(2);
pub(crate) const SUBSTITUTIONS_INFO_ID: ProviderId = ProviderId::builtin(3);
pub(crate) const CONFIG_INFO_ID: ProviderId = ProviderId::builtin(4);
pub(crate) const COMPILATION_CONTEXT_ID: ProviderId = ProviderId::builtin(5);
pub(crate) const CC_INFO_ID: ProviderId = ProviderId::builtin(6);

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
    /// preloaded `//builtins:providers.scl` and `//builtins:cc.scl` modules.
    pub fn new(
        globals: &Globals,
        providers_module: &FrozenModule,
        cc_module: &FrozenModule,
    ) -> Self {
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

                let load_from =
                    |module: &FrozenModule, name| load_provider(module.get(name).unwrap().as_ref());

                BuiltinProvidersInternal {
                    default_defaultinfo,
                    default_info,
                    cc_info: load_from(cc_module, "CcInfo"),
                    compilation_context: load_from(cc_module, "CompilationContext"),
                    config_info: load_from(providers_module, "ConfigInfo"),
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

    fn rebrand<'v>(
        &self,
        heap: &Heap<'v>,
        provider_type: impl for<'a, 'fv> FnOnce(
            &'a BuiltinProvidersInternal<'fv>,
        ) -> ValueTyped<'fv, ProviderType>,
    ) -> ValueTyped<'v, ProviderType> {
        self.0.by_ref_with_reconstructor(|inner, reconstructor| {
            reconstructor.edge(*heap).rebrand(provider_type(inner))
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
        ProviderInstance::alloc(*heap, self.rebrand(heap, provider_type), fields)
    }

    /// Creates a new `DefaultInfo` instance.
    pub fn new_default_info<'v>(
        &self,
        files: Value<'v>,
        executable: Value<'v>,
        heap: &Heap<'v>,
    ) -> ValueTyped<'v, ProviderInstance<'v>> {
        alloc_default_info(
            *heap,
            self.rebrand(heap, |inner| inner.default_info),
            files,
            executable,
        )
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

pub(crate) fn alloc_default_info<'v>(
    heap: Heap<'v>,
    provider_type: ValueTyped<'v, ProviderType>,
    files: Value<'v>,
    executable: Value<'v>,
) -> ValueTyped<'v, ProviderInstance<'v>> {
    ProviderInstance::alloc(heap, provider_type, &[files, executable])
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
/// Contains providers that are specific to GN.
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

            let config_info =
                ProviderType::new_builtin(CONFIG_INFO_ID, "ConfigInfo", &[("cc_info", Required)]);

            let inputs_value = heap.alloc(inputs);
            let substitutions_value = heap.alloc(substitutions);
            let config_info_value = heap.alloc(config_info);

            module.set("GnInputsInfo", edge.rebrand(inputs_value.to_value()));
            module.set(
                "GnSubstitutionsInfo",
                edge.rebrand(substitutions_value.to_value()),
            );
            module.set("ConfigInfo", edge.rebrand(config_info_value.to_value()));
        });

        module
            .freeze_named(FrozenHeapName::user("//builtins:providers.scl"))
            .unwrap()
    })
}

/// Registers and returns the built-in C++ provider types as a frozen module.
/// Preloaded as `//builtins:cc.scl`.
pub fn builtin_cc_module() -> FrozenModule {
    Module::with_temp_heap(|module: Module| {
        module.frozen_heap(|heap, edge| {
            let compilation_context =
                ProviderType::new_builtin(COMPILATION_CONTEXT_ID, "CompilationContext", &[]);
            let cc_info = ProviderType::new_builtin(
                CC_INFO_ID,
                "CcInfo",
                &[("compilation_context", Required)],
            );

            module.set(
                "CompilationContext",
                edge.rebrand(heap.alloc(compilation_context).to_value()),
            );
            module.set("CcInfo", edge.rebrand(heap.alloc(cc_info).to_value()));
        });

        module
            .freeze_named(FrozenHeapName::user("//builtins:cc.scl"))
            .unwrap()
    })
}

#[cfg(test)]
mod tests {
    use super::{builtin_cc_module, builtin_providers_module};

    #[test]
    fn test_builtin_provider_constructors() {
        let mut a = testutils::Assert::default();
        a.module_add(builtin_providers_module());
        a.module_add(builtin_cc_module());
        a.eq(
            r#"
load("//builtins:cc.scl", "CcInfo", "CompilationContext")
load("//builtins:providers.scl", "ConfigInfo")
repr(ConfigInfo(cc_info = CcInfo(compilation_context = CompilationContext())))
"#,
            "ConfigInfo(cc_info = CcInfo(compilation_context = CompilationContext()))".to_string(),
        );
    }
}

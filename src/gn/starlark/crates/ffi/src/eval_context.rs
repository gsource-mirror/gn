// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::{
    cell::{Cell, OnceCell, RefCell},
    ptr::NonNull,
};

use allocative::Allocative;
use attr::AttrsExt as _;
use starlark::values::ProvidesStaticType;
use types::{CtxState, LabelRef, MacroOrigin, OutputType, PackageConfig, PackageRef, PathResolver};

use crate::{Scope, TargetRef, errors::Error, target::Target};

enum EvalContextKind {
    BzlFile,
    Macro {
        scope: NonNull<Scope>,
        origin: crate::bridge::ParseNodePtr,
        err: NonNull<crate::bridge::Err>,
        macro_origin: MacroOrigin,
        target_created: Cell<bool>,
        package_config: OnceCell<PackageConfig>,
    },
    RuleImpl {
        state: RefCell<CtxState<TargetRef>>,
    },
}

#[derive(Allocative, ProvidesStaticType)]
pub struct EvalContext {
    #[allocative(skip)]
    session: &'static crate::session::Session,
    #[allocative(skip)]
    package: &'static PackageRef,
    #[allocative(skip)]
    kind: EvalContextKind,
}

impl EvalContext {
    /// Creates a new `EvalContext` for evaluating a .bzl file.
    pub fn new_bzl_file(
        session: &'static crate::session::Session,
        package: &'static PackageRef,
    ) -> Self {
        Self {
            session,
            package,
            kind: EvalContextKind::BzlFile,
        }
    }

    /// Creates a new `EvalContext` for macro evaluation within a GN scope.
    pub fn new_macro(
        session: &'static crate::session::Session,
        scope: NonNull<Scope>,
        origin: crate::bridge::ParseNodePtr,
        err: NonNull<crate::bridge::Err>,
        macro_origin: MacroOrigin,
    ) -> Self {
        // Safety: The Scope pointer is valid and non-null for the duration of macro
        // evaluation.
        let scope_ref = unsafe { scope.as_ref() };
        // Safety: Package paths in GN scopes are interned and valid for the build
        // session.
        let package: &'static types::PackageRef =
            unsafe { types::util::extend_lifetime(scope_ref.package()) };

        Self {
            session,
            package,
            kind: EvalContextKind::Macro {
                scope,
                origin,
                err,
                macro_origin,
                target_created: Cell::new(false),
                package_config: OnceCell::new(),
            },
        }
    }

    /// Creates a new `EvalContext` for rule implementation execution.
    pub fn new_rule_impl(session: &'static crate::session::Session, target: TargetRef) -> Self {
        Self {
            session,
            package: target.package(),
            kind: EvalContextKind::RuleImpl {
                state: RefCell::new(CtxState::new(target)),
            },
        }
    }

    pub fn set_package_config(&self, config: PackageConfig) -> starlark::Result<()> {
        let EvalContextKind::Macro {
            macro_origin: MacroOrigin::Starlark,
            target_created,
            package_config,
            ..
        } = &self.kind
        else {
            return Err(Error::PackageRequiresBuildScl.into());
        };
        if target_created.get() {
            return Err(Error::PackageAfterRule.into());
        }
        package_config
            .set(config)
            .map_err(|_| Error::PackageCalledTwice.into())
    }
}

impl types::EvalContext for EvalContext {
    type Scope = crate::Scope;
    type Session = crate::session::Session;

    fn current_package(&self) -> &types::PackageRef {
        self.package
    }

    fn path_resolver(&self) -> &PathResolver {
        &self.session.path_resolver
    }

    fn session(&self) -> &Self::Session {
        self.session
    }

    fn current_toolchain(&self) -> LabelRef<'_> {
        match &self.kind {
            EvalContextKind::Macro { scope, .. } => {
                // Safety: The eval context is single-threaded, so we cannot have multiple
                // references at the same time.
                unsafe { scope.as_ref() }.settings().toolchain()
            },
            EvalContextKind::BzlFile => {
                unreachable!("There is no current file during bzl file evaluation")
            },
            EvalContextKind::RuleImpl { state, .. } => {
                let target = state.borrow().target;
                target.toolchain()
            },
        }
    }

    // EvalContext uses interior mutability to provide access to the mutable scope.
    #[allow(clippy::mut_from_ref)]
    fn require_macro(&self) -> starlark::Result<(std::pin::Pin<&mut Self::Scope>, MacroOrigin)> {
        match &self.kind {
            &EvalContextKind::Macro {
                mut scope,
                macro_origin,
                ..
            } => {
                // Safety: The eval context is single-threaded, so we cannot have multiple
                // references at the same time.
                Ok((
                    unsafe { std::pin::Pin::new_unchecked(scope.as_mut()) },
                    macro_origin,
                ))
            },
            _ => Err(Error::RequiresMacro.into()),
        }
    }

    fn require_bzl(&self) -> starlark::Result<()> {
        matches!(self.kind, EvalContextKind::BzlFile)
            .then_some(())
            .ok_or_else(|| Error::RequiresBzlFile.into())
    }

    fn require_rule_impl(&self) -> starlark::Result<&RefCell<CtxState<TargetRef>>> {
        match &self.kind {
            EvalContextKind::RuleImpl { state, .. } => Ok(state),
            _ => Err(Error::RequiresRuleImpl.into()),
        }
    }

    fn package_config(&self) -> &PackageConfig {
        match &self.kind {
            EvalContextKind::Macro { package_config, .. } => {
                package_config.get().unwrap_or(&PackageConfig::DEFAULT)
            },
            _ => &PackageConfig::DEFAULT,
        }
    }
}

impl attr::traits::EvalContextAttrExt for EvalContext {
    fn create_target(
        &self,
        target_type: Option<OutputType>,
        target_name: &str,
        scope: std::pin::Pin<&mut Scope>,
        rule: starlark::values::Value<'static>,
        attrs: Vec<attr::Attr>,
    ) -> starlark::Result<()> {
        debug_assert!(target_type.is_none_or(OutputType::is_creatable));
        let typed_rule =
            starlark::values::FrozenValueTyped::<'static, rule::Rule<'static, Self>>::new_err(
                rule,
            )?;
        let (mut err_ptr, origin) = match &self.kind {
            EvalContextKind::Macro {
                err,
                origin,
                target_created,
                ..
            } => {
                target_created.set(true);
                (*err, *origin)
            },
            _ => return Err(Error::RequiresMacro.into()),
        };
        // Safety: err_ptr is valid and pinned for evaluation duration.
        let err_pin = unsafe { std::pin::Pin::new_unchecked(err_ptr.as_mut()) };
        let item_ptr = crate::bridge::create_item(
            scope,
            origin,
            target_name,
            target_type.map_or("noop", Into::into),
            err_pin,
        );
        // Safety: err_ptr is valid for evaluation duration.
        unsafe { err_ptr.as_ref() }.into_result()?;
        let mut item_non_null =
            NonNull::new(item_ptr).expect("Item pointer is null but no error was set");
        // Safety: Item created in GN Scope item collector is heap-allocated, pinned,
        // and lives for session.
        let mut cxx = unsafe { std::pin::Pin::new_unchecked(item_non_null.as_mut()) };
        let current_toolchain = types::EvalContext::current_toolchain(self);
        let register = |deps: std::pin::Pin<&mut cxx::CxxVector<crate::bridge::LabelItemPair>>,
                        label: types::LabelRef<'_>,
                        toolchain: types::LabelRef<'_>| {
            crate::bridge::append_label_item_pair(
                deps,
                label.package().as_str(),
                label.name(),
                toolchain.package().as_str(),
                toolchain.name(),
            );
        };
        for dep in attrs.iter_deps(current_toolchain) {
            match dep {
                attr::AttrDep::Select(select) => {
                    // `select()` condition keys are evaluated in the target's
                    // configuration (`current_toolchain`), not the attribute's
                    // `cfg` transition (matching Bazel).
                    for label in select.condition_labels() {
                        register(
                            cxx.as_mut().starlark_select_conditions_mut(),
                            label,
                            current_toolchain,
                        );
                    }
                },
                attr::AttrDep::Unconditional(label, toolchain) => {
                    register(cxx.as_mut().starlark_deps_mut(), label, toolchain);
                },
            }
        }
        cxx.as_mut().unconditional_starlark_deps_registered();
        // Safety: `create_item` was called with `init_rust = false`, leaving
        // `rust_target_storage_` uninitialized after already pushing the
        // `Item` into the scope's item collector. There must be no early
        // returns between `create_item()` and `std::ptr::write()`, or `~Item()` would drop
        // uninitialized storage.
        unsafe {
            std::ptr::write(
                cxx.as_mut().claim_rust_target_storage(),
                Target {
                    rule: typed_rule.as_ref(),
                    attrs,
                    evaluated: Default::default(),
                },
            );
        }
        Ok(())
    }
}

rule::impl_ctx_methods!(EvalContext);

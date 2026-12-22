// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::cell::RefCell;

use crate::{CtxState, LabelRef, PackageRef, PathResolver, Scope, Session};

/// Where a macro evaluation originated from.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MacroOrigin {
    /// Invoked (potentially transitively) from a BUILD.gn | *.gni file.
    /// Eg. BUILD.gn -> gni template -> starlark macro -> starlark rule.
    Gn,
    /// Invoked from a Starlark (`BUILD.scl`) file.
    /// This is called only when there is no BUILD.gn file involved in the
    /// process.
    Starlark,
}

/// Package-level defaults configured via `package(...)` in `BUILD.scl`.
#[derive(Debug, Clone)]
pub struct PackageConfig {
    /// Default visibility patterns (in GN syntax) for targets in this package.
    pub default_visibility: Option<Vec<String>>,
    /// Default `testonly` flag for targets in this package.
    pub default_testonly: bool,
}

impl PackageConfig {
    /// Default empty `PackageConfig` (private visibility, `testonly = false`).
    pub const DEFAULT: Self = Self {
        default_visibility: None,
        default_testonly: false,
    };
}

/// The starlark Evaluator has an "extra" object that you can use to store
/// whatever metadata you want, accessible to any custom functions you write
/// in starlark.
///
/// This interface contains the specific features we need to access for our
/// bazel-like API.
pub trait EvalContext:
    for<'v> starlark::values::ProvidesStaticType<'v, StaticType = Self>
    + allocative::Allocative
    + 'static
{
    /// The session type associated with this context.
    type Session: Session;

    /// The scope type associated with this context.
    type Scope: Scope;

    /// Returns the package currently being evaluated.
    fn current_package(&self) -> &PackageRef;

    /// Returns the path resolver to map source files to output files.
    fn path_resolver(&self) -> &PathResolver;

    /// Returns the Starlark session.
    fn session(&self) -> &Self::Session;

    /// Returns the label of the current toolchain.
    fn current_toolchain(&self) -> LabelRef<'_>;

    /// Asserts that the current evaluation context is a macro context.
    /// Use when a function cannot be called from other contexts (eg.
    /// `static_library` cannot be called inside rule evaluation).
    /// Returns the scope of the place the macro was called from.
    #[allow(clippy::mut_from_ref)]
    fn require_macro(&self) -> starlark::Result<(std::pin::Pin<&mut Self::Scope>, MacroOrigin)>;

    /// Asserts that the current evaluation context is a bzl file context.
    fn require_bzl(&self) -> starlark::Result<()>;

    /// Asserts that the evaluator is executing a rule implementation, and
    /// returns the state of the rule implementation.
    fn require_rule_impl(
        &self,
    ) -> starlark::Result<&RefCell<CtxState<<Self::Session as Session>::TargetRef>>>;

    /// Returns the package-level configuration set by `package(...)`, or
    /// `PackageConfig::DEFAULT` if unset.
    fn package_config(&self) -> &PackageConfig {
        &PackageConfig::DEFAULT
    }
}

/// Extension trait to add the methods `.context` and `.set_context` to the
/// starlark Evaluator.
pub trait EvaluatorContextExt<'v, 'a, 'e> {
    /// Returns a reference to the evaluation context.
    fn context<C: EvalContext>(&self) -> &C;

    /// Sets the evaluation context on the evaluator.
    fn set_context<C: EvalContext>(&mut self, context: &'a C);
}

impl<'v, 'a, 'e> EvaluatorContextExt<'v, 'a, 'e> for starlark::eval::Evaluator<'v, 'a, 'e> {
    #[inline]
    fn context<C: EvalContext>(&self) -> &C {
        let extra = self.extra.as_ref();
        debug_assert!(extra.is_some(), "evaluator context not set");
        // Safety: extra is guaranteed to be set when executing within an evaluation context.
        let dyn_any = unsafe { extra.unwrap_unchecked() };
        debug_assert!(dyn_any.is::<C>(), "failed to downcast evaluator context");
        // Safety: dyn_any is guaranteed to be of type C in this context.
        unsafe { dyn_any.downcast_ref::<C>().unwrap_unchecked() }
    }

    #[inline]
    fn set_context<C: EvalContext>(&mut self, context: &'a C) {
        self.extra = Some(context);
    }
}

pub trait CtxMethods {
    fn methods() -> &'static starlark::environment::Methods;
    fn actions_methods() -> &'static starlark::environment::Methods;
    fn builtin_impl() -> starlark::values::Value<'static>;
}

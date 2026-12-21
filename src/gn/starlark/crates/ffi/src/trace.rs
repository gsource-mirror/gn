// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use crate::bridge;

const MAX_CXX: u8 = 15;

/// Trace event categories for Rust Starlark spans, extending `TraceItem::Type`.
#[derive(Clone, Copy, Debug, Eq, PartialEq, strum::FromRepr, strum::IntoStaticStr)]
#[strum(serialize_all = "snake_case")]
#[repr(u8)]
pub enum TraceType {
    StarlarkLoad = MAX_CXX + 1,
    StarlarkInvoke,
    StarlarkRuleImpl,
}

/// Writes the quoted JSON category name for a Rust `TraceType` to `out`.
pub fn write_trace_name(
    out: std::pin::Pin<&mut crate::bridge::StringOutputBuffer>,
    trace_type: u8,
) {
    let name = TraceType::from_repr(trace_type)
        .map(Into::<&'static str>::into)
        .unwrap_or("unknown");
    crate::StringOutputBuffer::new(out).append(("\"", name, "\""));
}

/// RAII guard that records a trace event in GN's trace log when tracing is enabled.
pub struct ScopedTrace(cxx::UniquePtr<bridge::TraceItem>);

impl ScopedTrace {
    /// Starts a new trace span if GN tracing is enabled, deferring evaluation of
    /// `name` until tracing is confirmed active.
    /// Indirectly used via scoped_trace!. Do not call directly.
    #[doc(hidden)]
    #[inline]
    pub fn new_internal<S: AsRef<str>>(trace_type: TraceType, name: impl FnOnce() -> S) -> Self {
        if bridge::TracingEnabled() {
            Self(bridge::NewTraceItem(trace_type as u8, name().as_ref()))
        } else {
            Self(cxx::UniquePtr::null())
        }
    }
}

impl Drop for ScopedTrace {
    fn drop(&mut self) {
        if !self.0.is_null() {
            bridge::FinishTraceItem(std::mem::replace(&mut self.0, cxx::UniquePtr::null()));
        }
    }
}

/// Creates a [`ScopedTrace`] if GN tracing is enabled, deferring evaluation of
/// the span name until tracing is confirmed active.
#[macro_export]
macro_rules! scoped_trace {
    // e.g. `scoped_trace!(TraceType::StarlarkLoad, "{label}")`
    // or   `scoped_trace!(TraceType::StarlarkRuleImpl, "{}:{}", dir, name)`
    ($trace_type:expr, $fmt:literal $(, $($arg:tt)*)?) => {
        $crate::trace::ScopedTrace::new_internal($trace_type, || format!($fmt $(, $($arg)*)?))
    };
    // e.g. `scoped_trace!(TraceType::StarlarkLoad, name_str)`
    ($trace_type:expr, $name:expr) => {
        $crate::trace::ScopedTrace::new_internal($trace_type, || $name)
    };
}

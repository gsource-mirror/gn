// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use std::{cell::RefCell, fmt, fmt::Display};

use allocative::Allocative;
use starlark::{
    environment::{Methods, MethodsBuilder},
    starlark_complex_value,
    values::{
        Freeze, FreezeResult, Freezer, ProvidesStaticType, StarlarkValue, StringValue, Trace, Value,
    },
};
use starlark_derive::{NoSerialize, starlark_module, starlark_value};

use crate::{Error, formatter::Formatter};

/// Internal representation of individual arguments stored in `Args`.
#[derive(Allocative, Clone, Debug, Freeze, NoSerialize, ProvidesStaticType, Trace)]
pub enum ArgValue<'v> {
    Scalar {
        arg_name: Option<StringValue<'v>>,
        value: Value<'v>,
        format: Option<Formatter<'v>>,
    },
    All {
        flag: Option<StringValue<'v>>,
        values: Value<'v>,
        map_each: Option<Value<'v>>,
        format_each: Option<Formatter<'v>>,
        before_each: Option<StringValue<'v>>,
        terminate_with: Option<StringValue<'v>>,
        omit_if_empty: bool,
        uniquify: bool,
    },
    Joined {
        flag: Option<StringValue<'v>>,
        values: Value<'v>,
        join_with: StringValue<'v>,
        map_each: Option<Value<'v>>,
        format_each: Option<Formatter<'v>>,
        format_joined: Option<Formatter<'v>>,
        omit_if_empty: bool,
        uniquify: bool,
    },
}

/// The Starlark `Args` object used to construct command lines for actions.
#[derive(Allocative, Debug, Default, NoSerialize, ProvidesStaticType, Trace)]
pub struct Args<'v> {
    /// List of arguments added to the builder.
    pub(crate) arguments: RefCell<Vec<ArgValue<'v>>>,
    /// Whether this `Args` instance has been frozen.
    frozen: bool,
}

starlark_complex_value!(pub Args);

// Safety: `Args<'static>` is only shared across threads once frozen, at which point `frozen` is
// `true` and `arguments` is never mutably borrowed again.
unsafe impl Sync for Args<'static> {}

impl<'v> Display for Args<'v> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "args")
    }
}

#[starlark_value(type = "Args")]
impl<'v> StarlarkValue<'v> for Args<'v> {
    type Canonical = Self;

    fn get_methods() -> Option<&'static Methods> {
        starlark::methods_static!(RES = args_methods);
        Some(RES.methods())
    }
}

impl<'v> Freeze<'v> for Args<'v> {
    type Frozen<'fv> = Args<'fv>;

    fn freeze<'fv>(self, freezer: &Freezer<'v, 'fv>) -> FreezeResult<Self::Frozen<'fv>> {
        let arguments = self
            .arguments
            .into_inner()
            .into_iter()
            .map(|arg| arg.freeze(freezer))
            .collect::<Result<Vec<_>, _>>()?;
        Ok(Args {
            arguments: RefCell::new(arguments),
            frozen: true,
        })
    }
}

// Inline it to ensure that the error doesn't actually need to be passed as a
// function parameter.
#[inline]
fn arg_name_and_value<'v>(
    arg_name_or_value: Value<'v>,
    value: Option<Value<'v>>,
    err: Error,
) -> starlark::Result<(Option<StringValue<'v>>, Value<'v>)> {
    if let Some(val) = value {
        if let Some(arg_name) = StringValue::new(arg_name_or_value) {
            Ok((Some(arg_name), val))
        } else {
            Err(starlark::Error::from(err))
        }
    } else {
        Ok((None, arg_name_or_value))
    }
}

fn get_mutable_args<'v>(
    this: Value<'v>,
) -> starlark::Result<std::cell::RefMut<'v, Vec<ArgValue<'v>>>> {
    let args = this.downcast_ref::<Args<'v>>().unwrap();
    if args.frozen {
        Err(starlark::Error::new_other(Error::CannotMutateFrozenArgs))
    } else {
        Ok(args.arguments.borrow_mut())
    }
}

/// Registers the Starlark methods of the `Args` class (`add`, `add_all`,
/// `add_joined`).
#[starlark_module]
pub fn args_methods(builder: &mut MethodsBuilder) {
    fn add<'v>(
        this: Value<'v>,
        arg_name_or_value: Value<'v>,
        value: Option<Value<'v>>,
        #[starlark(require = named)] format: Option<Formatter<'v>>,
    ) -> starlark::Result<Value<'v>> {
        let mut args = get_mutable_args(this)?;

        let (arg_name, value) =
            arg_name_and_value(arg_name_or_value, value, Error::ExpectedAddStringFlag)?;

        args.push(ArgValue::Scalar {
            arg_name,
            value,
            format,
        });
        Ok(this)
    }

    fn add_all<'v>(
        this: Value<'v>,
        arg_name_or_values: Value<'v>,
        values: Option<Value<'v>>,
        #[starlark(require = named)] map_each: Option<Value<'v>>,
        #[starlark(require = named)] format_each: Option<Formatter<'v>>,
        #[starlark(require = named)] before_each: Option<StringValue<'v>>,
        #[starlark(require = named)] terminate_with: Option<StringValue<'v>>,
        #[starlark(require = named, default = true)] omit_if_empty: bool,
        #[starlark(require = named, default = false)] uniquify: bool,
        #[starlark(require = named)] allow_closure: Option<bool>,
    ) -> starlark::Result<Value<'v>> {
        // See a comment on the error message for more details on why this is needed.
        if map_each.is_some() && allow_closure.is_none() {
            return Err(Error::MapEachRequiresAllowClosure.into());
        }

        let mut args = get_mutable_args(this)?;

        let (flag, values) =
            arg_name_and_value(arg_name_or_values, values, Error::ExpectedAddAllStringFlag)?;

        args.push(ArgValue::All {
            flag,
            values,
            map_each,
            format_each,
            before_each,
            terminate_with,
            omit_if_empty,
            uniquify,
        });
        Ok(this)
    }

    fn add_joined<'v>(
        this: Value<'v>,
        arg_name_or_values: Value<'v>,
        values: Option<Value<'v>>,
        #[starlark(require = named)] join_with: StringValue<'v>,
        #[starlark(require = named)] map_each: Option<Value<'v>>,
        #[starlark(require = named)] format_each: Option<Formatter<'v>>,
        #[starlark(require = named)] format_joined: Option<Formatter<'v>>,
        #[starlark(require = named, default = true)] omit_if_empty: bool,
        #[starlark(require = named, default = false)] uniquify: bool,
        #[starlark(require = named)] allow_closure: Option<bool>,
    ) -> starlark::Result<Value<'v>> {
        // See a comment on the error message for more details on why this is needed.
        if map_each.is_some() && allow_closure.is_none() {
            return Err(Error::MapEachRequiresAllowClosure.into());
        }

        let mut args = get_mutable_args(this)?;

        let (flag, values) = arg_name_and_value(
            arg_name_or_values,
            values,
            Error::ExpectedAddJoinedStringFlag,
        )?;

        args.push(ArgValue::Joined {
            flag,
            values,
            join_with,
            map_each,
            format_each,
            format_joined,
            omit_if_empty,
            uniquify,
        });
        Ok(this)
    }
}

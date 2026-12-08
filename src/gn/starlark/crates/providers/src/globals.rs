use starlark::{
    environment::GlobalsBuilder,
    eval::Evaluator,
    values::{Value, ValueTyped, none::NoneOr},
};
use starlark_derive::starlark_module;

use crate::Error;

/// Registers the global `provider()` function.
#[starlark_module]
fn register_provider_global(builder: &mut GlobalsBuilder) {
    fn provider<'v>(
        #[starlark(require = named)] fields: Value<'v>,
        #[starlark(require = named)] init: Option<NoneOr<Value<'v>>>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let mut field_names = Vec::new();
        for field in fields
            .iterate(eval.heap())
            .map_err(|_| Error::FieldsMustBeIterable)?
        {
            let s = field
                .unpack_str()
                .ok_or(Error::FieldsMustBeStrings)?
                .to_owned();
            field_names.push(s);
        }

        let init = match init {
            None | Some(NoneOr::None) => None,
            Some(NoneOr::Other(f)) => Some(f),
        };
        let has_init = init.is_some();
        let provider_val = eval
            .heap()
            .alloc_complex(crate::provider_type::ProviderType::new(field_names, init)?);
        if has_init {
            let raw = eval.heap().alloc_complex(
                crate::provider_type::ProviderRawConstructor::new(
                    ValueTyped::new_err(provider_val).unwrap(),
                ),
            );
            Ok(eval.heap().alloc((provider_val, raw)))
        } else {
            Ok(provider_val)
        }
    }
}

pub fn register_providers(builder: &mut GlobalsBuilder) {
    register_provider_global(builder);
    crate::builtins::register_builtin_providers_globals(builder);
}

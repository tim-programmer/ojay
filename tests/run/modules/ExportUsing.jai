// Module exporting top-level `using` struct variable and enum, plus a private
// `#scope_module` `using` that must not leak to importers.

Api :: struct {
    add: (s32, s32) -> s32;
    scale: s32;
}

Flag :: enum_flags u32 {
    NONE  :: 0;
    READ  :: 1;
    WRITE :: 2;
}

api: Api;
using api;
using Flag;

#scope_module
Secret :: struct {
    hidden_val: s32;
}
secret: Secret;
using secret;

#scope_export

impl_add :: (a: s32, b: s32) -> s32 {
    return a + b;
}

init_export_using :: () {
    api.add = impl_add;
    api.scale = 10;
    secret.hidden_val = 99;
}

get_hidden :: () -> s32 {
    return hidden_val;
}
